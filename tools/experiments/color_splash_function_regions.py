from pathlib import Path
import re,json,bisect,hashlib,concurrent.futures,subprocess,shlex,time
# Experimental sidecar, never the production emitter. Output contains game-
# derived code and must stay outside source control. Runtime defaults are not
# changed. See docs/investigations/2026-12-01-function-dispatch-regions.md.
import argparse
parser=argparse.ArgumentParser(description="Emit temporary call-connected PPC regions from an existing C++ export")
parser.add_argument('--root',type=Path,default=Path(__file__).resolve().parents[2])
parser.add_argument('--export',dest='export_path',type=Path)
parser.add_argument('--output',type=Path,required=True)
parser.add_argument('--hot-shards',required=True,help='Comma-separated four-digit shard IDs')
parser.add_argument('--max-blocks',type=int,default=2560)
parser.add_argument('--region-limit',type=int,default=48,help='Packing target; a larger loop component remains indivisible')
parser.add_argument('--call-depth',type=int,default=16)
parser.add_argument('--jobs',type=int,default=3)
parser.add_argument('--plan-only',action='store_true')
args=parser.parse_args()
ROOT=args.root.resolve();EXPORT=(args.export_path or ROOT/'export/color-splash').resolve();OUT=args.output.resolve()
if OUT==EXPORT or OUT in EXPORT.parents or EXPORT in OUT.parents:
 parser.error('output must be separate from and outside the original export')
if OUT.exists() and any(OUT.iterdir()):parser.error('output must be a new or empty directory')
if min(args.max_blocks,args.region_limit,args.call_depth,args.jobs)<1:parser.error('limits must be positive')
HOT=args.hot_shards.split(',')
if not HOT or any(not re.fullmatch(r'[0-9]{4}',n) for n in HOT):parser.error('hot shards must be four-digit IDs')
OUT.mkdir(parents=True,exist_ok=True);(OUT/'.gitignore').write_text('*\n')
MAX_BLOCKS=args.max_blocks;REGION_LIMIT=args.region_limit;CALL_DEPTH=args.call_depth
files=sorted(EXPORT.glob('block_*.cpp'));bounds=[]
for p in files:
 with p.open() as f:prefix=f.read(600)
 m=re.search(r'extern "C" void recomp_([0-9A-F]{8})',prefix);assert m,p
 bounds.append((int(m[1],16),p))
assert [x[0] for x in bounds]==sorted(x[0] for x in bounds)
starts=[x[0] for x in bounds];loaded={};blocks={}
def load_shard(path):
 n=path.stem.split('_')[1]
 if n in loaded:return
 source=path.read_text();found={int(m[1],16):m[0] for m in re.finditer(r'extern "C" void recomp_([0-9A-F]{8})\(.*?^\}',source,re.S|re.M)}
 dispatcher=re.search(r'extern "C" void dispatch_recompiled_blocks_\d+\(.*?^\}',source,re.S|re.M)[0]
 cases={int(m[1],16):m[2] for m in re.finditer(r'        case 0x([0-9A-F]{8}):\n(.*?)(?=        (?:case |default:))',dispatcher,re.S)}
 assert found.keys()==cases.keys()
 loaded[n]={'source':source,'pcs':list(found)}
 for pc,full in found.items():
  body=full[full.index('{')+1:full.rfind('}')]
  words=re.findall(r'// 0x([0-9A-F]{8}): 0x([0-9A-F]{8})',body);assert words
  last,word=(int(x,16) for x in words[-1]);op=word>>26;following=(last+4)&0xffffffff
  call=None;targets=[];continuation=None
  direct=re.search(r'ppc::b\(cpu, (0x[0-9A-F]{8}), (true|false)\);',body)
  cond=re.search(r'ppc::bc\(cpu, (0x[0-9A-F]{8}),',body)
  if op==18:
   if direct:
    target=int(direct[1],16)
    if direct[2]=='true':call=target;continuation=following;targets=[following]
    else:targets=[target]
  elif op==16:
   if cond:targets=[int(cond[1],16),following]
  elif op==19 and ((word>>1)&1023) in [16,528]:
   if word&1:continuation=following;targets=[following]
   elif ((word>>21)&0x14)!=0x14:targets=[following]
  elif op!=17:targets=[following]
  # Relocated BL targets are deliberately unknown; the original helper resolves
  # the actual PC and the normal executor handles that import/transition.
  invocation=re.search(rf'^\s*recomp_{pc:08X}\(cpu,\s*memory\);',cases[pc],re.M);assert invocation,hex(pc)
  guards=cases[pc][:invocation.start()]
  assert f'range_has_patch(0x{pc:08X},' in guards
  blocks[pc]={'body':body,'guards':guards,'count':len(words),'shard':n,'targets':list(dict.fromkeys(targets)),'call':call,'continuation':continuation,'first_word':int(words[0][1],16)}
def get(pc):
 if pc in blocks:return blocks[pc]
 if pc>=0xc0000000:return None
 i=bisect.bisect_right(starts,pc)-1
 if i<0:return None
 load_shard(bounds[i][1]);return blocks.get(pc)
for n in HOT:load_shard(EXPORT/f'block_{n}.cpp')
selected=set(pc for pc,b in blocks.items() if b['shard'] in HOT and not re.search(r'\breturn\b',b['body']))
original_selected=len(selected)
if original_selected>MAX_BLOCKS:parser.error(f'initial hot shards select {original_selected} blocks, exceeding --max-blocks={MAX_BLOCKS}')
# Add bounded small callees, following both branch arms and call continuations,
# without expanding recursively through the entire title.
queue=sorted({blocks[pc]['call'] for pc in selected if blocks[pc]['call'] is not None})
for entry in queue:
 if len(selected)>=MAX_BLOCKS:break
 pending=[entry];seen=set()
 while pending and len(seen)<REGION_LIMIT and len(selected)<MAX_BLOCKS:
  pc=pending.pop(0)
  if pc in seen:continue
  seen.add(pc);b=get(pc)
  if b is None or re.search(r'\breturn\b',b['body']):continue
  selected.add(pc)
  pending.extend(x for x in b['targets'] if x not in seen)
# Infer candidate function entries from direct calls and ABI-style prologues.
# These are grouping hints, never semantic assumptions: every block is checked.
entries={blocks[pc]['call'] for pc in selected if blocks[pc]['call'] in selected}
for pc in selected:
 w=blocks[pc]['first_word']
 if w==0x7c0802a6 or (w>>26==37 and ((w>>21)&31)==1 and ((w>>16)&31)==1):entries.add(pc)
incoming={pc:[] for pc in selected}
for pc in selected:
 for target in blocks[pc]['targets']:
  if target in selected:incoming[target].append(pc)
entries.update(pc for pc in selected if not incoming[pc])
# Strongly connected components are indivisible. A block-count limit must
# not cut a hot loop into repeated host calls. Prefer the fallthrough side of
# conditionals when packing the remaining straight-line components.
graph={pc:[t for t in blocks[pc]['targets'] if t in selected] for pc in selected}
index={};low={};stack=[];active=set();components=[]
def visit(pc):
 index[pc]=low[pc]=len(index);stack.append(pc);active.add(pc)
 for t in graph[pc]:
  if t not in index:visit(t);low[pc]=min(low[pc],low[t])
  elif t in active:low[pc]=min(low[pc],index[t])
 if low[pc]==index[pc]:
  c=[]
  while True:
   t=stack.pop();active.remove(t);c.append(t)
   if t==pc:break
  components.append(sorted(c))
for pc in sorted(selected):
 if pc not in index:visit(pc)
component={pc:i for i,c in enumerate(components) for pc in c}
entry_components={component[pc] for pc in entries}
assigned={};groups=[]
def assign(entry):
 if entry in assigned:return
 i=len(groups);group=[];pending=[component[entry]];seen=set()
 while pending:
  ci=pending.pop(0)
  if ci in seen:continue
  seen.add(ci);nodes=components[ci]
  if any(pc in assigned for pc in nodes):continue
  if ci!=component[entry] and ci in entry_components:continue
  # An oversized SCC is still kept intact; its size is reported explicitly.
  if group and len(group)+len(nodes)>REGION_LIMIT:continue
  for pc in nodes:assigned[pc]=i
  group.extend(nodes)
  edges=[]
  for pc in nodes:
   following=pc+blocks[pc]['count']*4
   for t in graph[pc]:
    if component[t]!=ci:edges.append((t!=following,abs(t-pc),component[t]))
  pending=[x[2] for x in sorted(edges)]+pending
 groups.append(group)
for entry in sorted(entries):assign(entry)
for pc in sorted(selected):assign(pc)
assert set(assigned)==selected and sum(map(len,groups))==len(selected)
header=['#pragma once\n#include "runtime/executor.h"\n#include <atomic>\nnamespace formed {\nusing namespace nwii::runtime;\nstruct Flow { unsigned depth{}; bool deferred{}; };\nusing Region=void(*)(CPUContext&,GuestMemory&,Flow&);\nRegion lookup(uint32_t pc);\nbool run(CPUContext&,GuestMemory&);\nextern std::atomic<bool> enabled;\nstruct Metrics { uint64_t entries{},instructions{},stops{}; };\nextern Metrics metrics; // temporary cooperative-only diagnostic\n']
for i in range(len(groups)):header.append(f'void region_{i}(CPUContext&,GuestMemory&,Flow&);\n')
header.append('}\n');(OUT/'regions.h').write_text(''.join(header))
units=[];direct_calls=tail_edges=local_edges=0
for chunk in range(0,len(groups),8):
 text=['#include "regions.h"\n#include "runtime/patch_guard.h"\n#include "runtime/ppc_semantics.h"\nnamespace formed {\n']
 for i in range(chunk,min(chunk+8,len(groups))):
  group=groups[i]
  text.append(f'void region_{i}(CPUContext& cpu,GuestMemory& memory,Flow& flow) {{\n    if(cpu.native_executor && cpu.native_executor->is_patched(cpu.pc)) {{flow.deferred=true;return;}}\n    switch(cpu.pc) {{\n')
  for pc in group:text.append(f'    case 0x{pc:08X}: goto block_{pc:08X};\n')
  text.append('    default: return;\n    }\n')
  for pc in group:
   b=blocks[pc];guards=b['guards'].replace('return;','{flow.deferred=true;return;}')
   text.append(f'block_{pc:08X}:\n    if(cpu.instruction_count>=cpu.native_instruction_endpoint) {{flow.deferred=true;return;}}\n'+guards+'    {\n'+b['body']+'\n    }\n')
   target=b['call'];cont=b['continuation']
   if target in assigned:
    dest=assigned[target];direct_calls+=1
    text.append(f'    if(cpu.pc==0x{target:08X}) {{\n        if(flow.depth>={CALL_DEPTH}) {{flow.deferred=true;return;}}\n        ++flow.depth;region_{dest}(cpu,memory,flow);--flow.depth;\n        if(flow.deferred) return;\n')
    if cont in assigned and assigned[cont]==i:
     text.append(f'        if(cpu.pc==0x{cont:08X}) {{\n            if(cpu.native_executor && cpu.native_executor->is_patched(cpu.pc)) {{flow.deferred=true;return;}}\n            goto block_{cont:08X};\n        }}\n')
    text.append('        return;\n    }\n')
   for target in b['targets']:
    if target not in assigned:continue
    dest=assigned[target]
    if dest==i:
     local_edges+=1;text.append(f'    if(cpu.pc==0x{target:08X}) goto block_{target:08X};\n')
    else:
     tail_edges+=1;text.append(f'    if(cpu.pc==0x{target:08X}) {{\n        if(flow.depth>={CALL_DEPTH}) {{flow.deferred=true;return;}}\n        ++flow.depth;region_{dest}(cpu,memory,flow);--flow.depth;return;\n    }}\n')
   text.append('    return;\n')
  text.append('}\n')
 text.append('}\n');name=f'regions_{chunk//8:03d}';(OUT/(name+'.cpp')).write_text(''.join(text));units.append(name)
cap=1
while cap<len(selected)*2:cap*=2
table=[None]*cap
for pc,i in sorted(assigned.items()):
 h=(((pc>>2)*0x9e3779b1)&0xffffffff)&(cap-1)
 while table[h] is not None:h=(h+1)&(cap-1)
 table[h]=(pc,i)
text=['#include "regions.h"\nnamespace formed {\nstd::atomic<bool> enabled{false};\nMetrics metrics;\nstruct Slot { uint32_t pc; Region fn; };\nstatic const Slot slots[]={\n']
for slot in table:text.append('{0,nullptr},\n' if slot is None else f'{{0x{slot[0]:08X},region_{slot[1]}}},\n')
text.append(f'''}};
Region lookup(uint32_t pc) {{
    uint32_t i=((pc>>2)*0x9e3779b1u)&{cap-1};
    for(;;i=(i+1)&{cap-1}) {{
        if(!slots[i].fn) return nullptr;
        if(slots[i].pc==pc) return slots[i].fn;
    }}
}}
bool run(CPUContext& cpu,GuestMemory& memory) {{
    if(cpu.native_executor==nullptr) return false;
    const auto fn=lookup(cpu.pc);
    if(!fn) return false;
    const auto before=cpu.instruction_count;
    Flow flow;fn(cpu,memory,flow);
    ++metrics.entries;metrics.instructions+=cpu.instruction_count-before;
    metrics.stops+=flow.deferred;
    return true;
}}
}}
''');(OUT/'lookup.cpp').write_text(''.join(text));units.append('lookup')
facts={'hot_shards':HOT,'loaded_shards':list(loaded),'initial_blocks':original_selected,'selected_blocks':len(selected),'regions':groups,'local_edges':local_edges,'direct_calls':direct_calls,'tail_edges':tail_edges,'region_limit':REGION_LIMIT,'atomic_loop_components':len(components),'max_region_blocks':max(map(len,groups)),'call_depth_limit':CALL_DEPTH,'units':units,'blocks':{f'{pc:08X}':{k:blocks[pc][k] for k in ['shard','count','call','continuation','targets']}|{'region':assigned[pc],'body_sha256':hashlib.sha256(blocks[pc]['body'].encode()).hexdigest()} for pc in sorted(selected)},'all_pcs':{n:loaded[n]['pcs'] for n in loaded}}
(OUT/'facts.json').write_text(json.dumps(facts,indent=2))
print(json.dumps({k:facts[k] for k in ['initial_blocks','selected_blocks','local_edges','direct_calls','tail_edges']}),'regions',len(groups),'loaded shards',len(loaded),flush=True)
if args.plan_only:raise SystemExit(0)
flags=(ROOT/'build/color-splash/CMakeFiles/paper-mario-color-splash-recompiled.dir/flags.make').read_text();inc=shlex.split(re.search('^CXX_INCLUDES = (.*)$',flags,re.M)[1]);opts=shlex.split(re.search('^CXX_FLAGS = (.*)$',flags,re.M)[1]);start=time.monotonic()
def compile(name):
 p=subprocess.run(['/usr/bin/c++',*inc,*opts,'-iquote',str(OUT),'-c',str(OUT/(name+'.cpp')),'-o',str(OUT/(name+'.o'))],capture_output=True,text=True);(OUT/(name+'.log')).write_text(p.stdout+p.stderr);return {'unit':name,'exit':p.returncode,'error':p.stderr[-1300:] if p.returncode else ''}
with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as pool:results=list(pool.map(compile,units))
(OUT/'compile-status.json').write_text(json.dumps(results,indent=2));print('compile seconds',round(time.monotonic()-start,2),'failures',[x for x in results if x['exit']],flush=True)
if any(x['exit'] for x in results):raise SystemExit(1)
