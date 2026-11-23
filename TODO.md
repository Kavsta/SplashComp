# Project backlog

- [ ] Add a native controller configuration interface with device selection,
  button mapping, and saved profiles, with usability comparable to Dolphin or
  Cemu. Feed the selected controller into the native runtime's VPAD input.
- [ ] Resolve the Color Splash rendering chain. A caller turns an absent
  optional `+0x24` texture pointer into address `0x4`; `GX2InitTextureRegs`
  previously wrote into reserved low guest memory, enabling the later
  `0xFFE80000` read fault. The HLE now rejects the observed null-derived
  texture pointer `0x4`;
  a 1-billion-instruction headless run reached its budget without that fault.
  The run still shows repeated null transform writes to addresses `0x0`–`0x2C`,
  but a later windowed run displayed coherent Color Splash title-screen art;
  its log reached 108 presented frames with 378 draws and no guest fault. An
  earlier autoshot showed malformed graphics. Inspect later frames and gameplay
  before calling rendering stable.
  New trace shows the source resource object is non-null, but its length at
  `+0x14` is zero; guest code passes that zero length into the parser, which
  still constructs the empty `0x5C` object. `0x000CC270` is a separate guest
  address; this run did not hit the existing read probe there.
  The EU and USA `data_btl.elf.lz` and `data_btl_map.elf.lz` files have matching
  SHA-256 hashes, so a region-only asset difference is ruled out for this path.
  Filesystem handling now distinguishes the two access patterns: explicit
  `.bfres.lz` `FSReadFileWithPos` reads stay raw for the guest LZ decoder, while
  a localized alias request without `.lz` is host-decoded when it resolves to
  a `.bfres.lz` file. The `BootBg.EUR_` alias was verified to return the full
  991,232-byte decoded BFRES and the parser saw `FRES` magic. Startup advanced
  beyond the prior `Mask_HP` and `BootBg` faults. The latest run still presents
  frames, but then faults at `0x026A4DB8` reading halfword from `0xA2A9A764`.
  Registers show the parser's current candidate pointer at `0xA2A9A740`,
  outside the runtime's configured MEM1/MEM2/framebuffer guest mappings. This
  is a separate bad-pointer/data-structure problem, not an absent MEM2 mapping.
  The faulting candidate is formed by adding the row's stored relative offset
  `0x68000300` to `0x3AA9A440`. The enclosing resource is the explicitly read
  `Effect/Common.bfres.lz`: its PMCS header and LZ stream independently decode
  to a 25,843,200-byte `FRES` file, matching the guest's requested body size.
  That row value is not a valid relative offset. A focused write trace then
  proved the cause: the guest LZ routine writes expanded output over unread
  compressed input because both occupy overlapping ranges in the same buffer.
  A diagnostic build stages the 12,845,009-byte compressed stream in guest
  scratch memory for this one asset; the same parser then walks all 86 rows
  with valid offsets and advances past the previous fault without crashing.
  This is a confirmed decoder-buffer overlap issue, not bad table metadata or
  missing MEM2. The title scene is coherent through swap 89; the font-atlas
  corruption and large triangle first appear at swap 90 with auto-button input
  disabled. The suspicious draw is GX2 primitive mode `0x13` (RECTS), count
  208, using the font atlas. Cemu's Metal path confirms that this mode consumes
  three indices per rectangle and synthesizes the fourth corner. A targeted
  constant-indexed shader path now expands the draw into 69 quads, and the
  triangle-list renderer submits them as two triangles each. The run still
  shows atlas/line corruption, so this is not yet a rendering fix; next trace
  the generated corner ordering, shader uniform mapping, and sampled texture
  state against Cemu. The RGBA8 `GX2CopySurface` format (`0x16`) is now accepted;
  the latest observed run passes that call and stops later in a display list
  at `GX2ClearColor: unsupported GX2 color clear surface` (PC `0xC0004E98`, LR
  `0x02384C9C`). Investigate that clear-surface descriptor before another
  visual run. WWHD Recomp documents RECT primitives as an unimplemented gap
  because WWHD does not use them, so it has no drop-in fix for this title;
  Cemu's Metal implementation remains the relevant reference.
- [ ] Implement the Paper Mario HLE imports currently reported missing (82
  import slots, 81 unique symbols). Static analysis found 372 direct call
  sites. Start with coreinit allocation/thread/file APIs, then LZMA, audio,
  GX2/DMAE, and finally BOSS/sysapp/H.264; check runtime reachability and
  expected ABI behavior before registering each implementation.
