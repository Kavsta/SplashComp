"""Build a separate GPU workload diagnostic from an existing Color Splash build.

Suppression modes intentionally change rendering. Their throughput is not a
playable FPS result. Shader optimization is disabled in this diagnostic so the
workload comparison has one variable. Never commit generated output or binaries.
See docs/investigations/2026-12-01-major-bottlenecks.md.
"""
import argparse
from pathlib import Path
import json,re,shlex,subprocess,time
parser=argparse.ArgumentParser(description=__doc__)
parser.add_argument('--root',type=Path,default=Path(__file__).resolve().parents[2])
parser.add_argument('--build-dir',type=Path)
parser.add_argument('--output',type=Path,required=True)
parser.add_argument('--emit-only',action='store_true',help='Write diagnostic headers without compiling')
args=parser.parse_args()
R=args.root.resolve();B=(args.build_dir or R / 'build' / 'color-splash').resolve();P=args.output.resolve()
if P==R or P in R.parents or R in P.parents:parser.error('output must be outside and separate from the checkout')
if P.exists() and (not P.is_dir() or any(P.iterdir())):parser.error('output must be a new or empty directory')
P.mkdir(parents=True,exist_ok=True);(P/'.gitignore').write_text('*\n')
H=P/'include/runtime';H.mkdir(parents=True,exist_ok=True)
s=(R/'nWiiURuntime/include/runtime/splash_gpu.h').read_text()
s=s.replace('SDL_DrawGPUIndexedPrimitives(pass,','workload_draw(pass,')
needle='    void stage_settings(';assert s.count(needle)==1
s=s.replace(needle,'''    // Diagnostic only: compare unchanged CPU recording against tiny/no draw work.
    void workload_probe(unsigned mode) {
        if(mode==workload_probe_) return;
        flush();workload_probe_=mode;
        std::fprintf(stderr,"GPU-WORKLOAD-PROBE mode=%u\\n",mode);
    }
'''+needle)
needle='private:\n';assert s.count(needle)==1
s=s.replace(needle,needle+'''    unsigned workload_probe_{};
    void workload_draw(SDL_GPURenderPass* pass,uint32_t indices,uint32_t instances,
                       uint32_t first_index,int32_t vertex_offset,uint32_t first_instance) {
        if(workload_probe_==2) return;
        if(workload_probe_==1) { const SDL_Rect one{0,0,1,1};SDL_SetGPUScissor(pass,&one); }
        SDL_DrawGPUIndexedPrimitives(pass,indices,instances,first_index,vertex_offset,first_instance);
    }
''')
(H/'splash_gpu.h').write_text(s)
s=(R/'nWiiURuntime/include/runtime/splash_renderer.h').read_text();s=s.replace('stage_profile, resident_geometry };','stage_profile, resident_geometry, fragment_probe, draw_probe };')
s=s.replace('const auto next = text == "resident-geometry"','const auto next = text == "probe-fragments" ? CaptureExperiment::fragment_probe\n            : text == "probe-draws" ? CaptureExperiment::draw_probe\n            : text == "resident-geometry"')
s=s.replace('next == CaptureExperiment::resident_geometry ? "resident-geometry" :','next == CaptureExperiment::fragment_probe ? "probe-fragments" :\n                next == CaptureExperiment::draw_probe ? "probe-draws" :\n                next == CaptureExperiment::resident_geometry ? "resident-geometry" :')
s=s.replace('sync_experiment == CaptureExperiment::resident_geometry;','sync_experiment == CaptureExperiment::resident_geometry ||\n                                        sync_experiment == CaptureExperiment::fragment_probe ||\n                                        sync_experiment == CaptureExperiment::draw_probe;')
needle='        uniform_reserve_ = async != nullptr';assert s.count(needle)==1
s=s.replace(needle,'''        if(gpu_)gpu_->workload_probe(sync_experiment==CaptureExperiment::fragment_probe?1:
                                    sync_experiment==CaptureExperiment::draw_probe?2:0);
'''+needle)
(H/'splash_renderer.h').write_text(s)

s=(H/'splash_gpu.h').read_text()
s=s.replace('    unsigned workload_probe_{};','    unsigned workload_probe_{},workload_width_{},workload_height_{};')
s=s.replace('if(workload_probe_==1) {', '''if(workload_probe_==1 ||
            (workload_probe_==3 && workload_width_==1024 && workload_height_==1024) ||
            (workload_probe_==4 && workload_width_==1280 && workload_height_==720) ||
            (workload_probe_==5 && workload_width_!=0 &&
              !(workload_width_==1024 && workload_height_==1024) &&
              !(workload_width_==1280 && workload_height_==720)) ||
            (workload_probe_==6 && workload_width_==0)) {''')
needle='case stream::StepKind::begin_pass: {\n                const auto& rec = stream_.draws()[step.draw];';assert needle in s;s=s.replace(needle,needle+'\n                workload_width_=rec.width;workload_height_=rec.height;')
s=s.replace('        if (trace_batch) SDL_PopGPUDebugGroup(command);','        workload_width_=workload_height_=0;\n        if (trace_batch) SDL_PopGPUDebugGroup(command);')
(H/'splash_gpu.h').write_text(s)
s=(H/'splash_renderer.h').read_text();s=s.replace('fragment_probe, draw_probe };','fragment_probe, draw_probe, shadow_probe, scene_probe, small_probe, direct_probe, shader_map };')
s=s.replace('const auto next = text == "probe-fragments"','''const auto next = text == "probe-shadow" ? CaptureExperiment::shadow_probe
            : text == "probe-scene" ? CaptureExperiment::scene_probe
            : text == "probe-small" ? CaptureExperiment::small_probe
            : text == "probe-direct" ? CaptureExperiment::direct_probe
            : text == "probe-map" ? CaptureExperiment::shader_map
            : text == "probe-fragments"''')
s=s.replace('next == CaptureExperiment::fragment_probe ? "probe-fragments" :','''next == CaptureExperiment::shadow_probe ? "probe-shadow" :
                next == CaptureExperiment::scene_probe ? "probe-scene" :
                next == CaptureExperiment::small_probe ? "probe-small" :
                next == CaptureExperiment::direct_probe ? "probe-direct" :
                next == CaptureExperiment::shader_map ? "probe-map" :
                next == CaptureExperiment::fragment_probe ? "probe-fragments" :''')
s=s.replace('sync_experiment == CaptureExperiment::draw_probe;','''sync_experiment == CaptureExperiment::draw_probe ||
                                        sync_experiment == CaptureExperiment::shadow_probe ||
                                        sync_experiment == CaptureExperiment::scene_probe ||
                                        sync_experiment == CaptureExperiment::small_probe ||
                                        sync_experiment == CaptureExperiment::direct_probe ||
                                        sync_experiment == CaptureExperiment::shader_map;''')
s=s.replace('sync_experiment==CaptureExperiment::draw_probe?2:0);','''sync_experiment==CaptureExperiment::draw_probe?2:
                                    sync_experiment==CaptureExperiment::shadow_probe?3:
                                    sync_experiment==CaptureExperiment::scene_probe?4:
                                    sync_experiment==CaptureExperiment::small_probe?5:
                                    sync_experiment==CaptureExperiment::direct_probe?6:0);''')
needle='        TargetDumpGroup dump_group;';assert s.count(needle)==1
s=s.replace(needle,r'''        if(capture_experiment_==CaptureExperiment::shader_map) {
            auto map_key=std::tuple{current_shader_hash_,state.vertex_shader_address,
                state.pixel_shader_address,output.width,output.height,blend_word};
            static std::set<decltype(map_key)> seen;
            if(seen.size()<256 && seen.insert(map_key).second) {
                std::fprintf(stderr,"GPU-SHADER-MAP swap=%u vs=%08X ps=%08X hash=%016llX width=%u height=%u mrt=%zu blend=%08X\n",
                    state.swap_count,state.vertex_shader_address,state.pixel_shader_address,
                    (unsigned long long)current_shader_hash_,output.width,output.height,
                    1+mrt_targets.size(),blend_word);
                if(const char* root=std::getenv("NWIIU_GPU_PROBE_DIR")) {
                    char stem[96];std::snprintf(stem,sizeof(stem),"ps-%08X-%016llX",state.pixel_shader_address,(unsigned long long)current_shader_hash_);
                    std::ofstream(std::filesystem::path(root)/(std::string(stem)+".frag.glsl"))<<translated.fragment_glsl;
                    std::ofstream(std::filesystem::path(root)/(std::string(stem)+".vert.glsl"))<<translated.vertex_glsl;
                }
            }
        }
'''+needle)
(H/'splash_renderer.h').write_text(s)

# Make suppression visible even when the caller supplies a baseline window title.
s=(H/'splash_renderer.h').read_text()
condition=' || '.join('capture_experiment_==CaptureExperiment::'+name for name in
    ['fragment_probe','draw_probe','shadow_probe','scene_probe','small_probe','direct_probe'])
needle_title='base_env != nullptr ? base_env : "nWiiURecomp", fps,'
assert s.count(needle_title)==1
s=s.replace(needle_title,'('+condition+') ? "GPU DIAGNOSTIC (reduced rendering)" : ('+needle_title.split(', fps,')[0]+'), fps,')
(H/'splash_renderer.h').write_text(s)
if args.emit_only:
 print(json.dumps({'output':str(P),'emitted_only':True}));raise SystemExit(0)

f=(B/'CMakeFiles/paper-mario-color-splash-native.dir/flags.make').read_text();inc=shlex.split(re.search('^CXX_INCLUDES = (.*)$',f,re.M)[1]);opts=shlex.split(re.search('^CXX_FLAGS = (.*)$',f,re.M)[1]);start=time.monotonic()
p=subprocess.run(['/usr/bin/c++','-I'+str(P/'include'),*inc,*opts,'-c',str(R/'export/color-splash/main.cpp'),'-o',str(P/'main.o')],capture_output=True,text=True);(P/'build-main.log').write_text(p.stdout+p.stderr)
if p.returncode:print(p.stderr[-3000:]);raise SystemExit(p.returncode)
link=shlex.split((B/'CMakeFiles/paper-mario-color-splash-native.dir/link.txt').read_text())
# Older game archives predate the optional optimizer. Link the identity version
# first in this diagnostic, whether or not the existing archive has that object.
# This also prevents NWIIU_SHADER_OPTIMIZE from confounding workload isolation.
optimizer=R/'nWiiURuntime/src/shader_optimizer.cpp'
if optimizer.exists():
 p=subprocess.run(['/usr/bin/c++',*inc,*opts,'-UNWIIU_HAVE_SPIRV_OPTIMIZER','-c',str(optimizer),'-o',str(P/'optimizer-disabled.o')],capture_output=True,text=True)
 (P/'build-optimizer.log').write_text(p.stdout+p.stderr)
 if p.returncode:print(p.stderr[-3000:]);raise SystemExit(p.returncode)
 link.insert(1,str(P/'optimizer-disabled.o'))
for i,x in enumerate(link):
 if x.startswith('@'):
  rsp=(B/x[1:]).read_text().replace('CMakeFiles/paper-mario-color-splash-native.dir/export/color-splash/main.cpp.o',str(P/'main.o'));target=P/Path(x[1:]).name;target.write_text(rsp);link[i]='@'+str(target)
link[link.index('-o')+1]=str(P/'paper-mario-color-splash-native');p=subprocess.run(link,cwd=B,capture_output=True,text=True);(P/'link.log').write_text(p.stdout+p.stderr);status={'exit_code':p.returncode,'seconds':time.monotonic()-start};(P/'build-status.json').write_text(json.dumps(status));print(status,flush=True)
if p.returncode:print(p.stderr[-3000:]);raise SystemExit(p.returncode)
