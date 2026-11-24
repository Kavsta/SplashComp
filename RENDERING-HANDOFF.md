# Rendering investigation handoff

Updated 2026-11-24. This note records the current Color Splash rendering
investigation and where the next work should resume.

## Current state

The game reaches its title screen and renders coherent title art. After input,
the movie/transition rendering path still falls back to the software renderer
with an `unbound GX2 uniform block` error. The latest diagnostic run ended at
its configured 10-billion-instruction budget without a guest memory fault.
The observed draw range is around draw 53,501.

## Evidence collected

- Pixel shader `0x6001EA20` is a 232-byte synthetic object generated for a raw
  PM4 shader display list. Its mode field is zero, its uniform-block count is
  zero, and its uniform-block metadata pointer is null. The actual shader
  program is carried separately in the display-list context registers.
- The shader translation reaches pixel uniform bank 0, vector 0 (`b[0].x`).
  The current renderer indexes `pixel_uniform_blocks` directly by that bank,
  but the diagnostic has no valid slot-0 binding at the failing draw.
- `GX2SetPixelUniformBlock` traces show regular writes to slots 7, 8, and 9,
  but none to slot 0 in the captured run.
- `GX2SetShaderModeEx` records the guest setting mode 1, followed by the
  synthesized fake shader object's mode 0 when the PM4 shader list rebinds it.
  This may be wrong state for the raw-PM4 path; verify how mode is meant to
  persist before changing it.
- `apply_patched_shader_list` in `nWiiURuntime/src/gx2_runtime.cpp` parses
  type-3 `IT_SET_CONTEXT_REG` packets to reconstruct shader objects. It does
  not currently decode type-3 `IT_SET_RESOURCE` packets or carry their
  resource descriptors into GX2 state.
- Cemu's official implementation of `GX2SetPixelUniformBlock` emits an
  `IT_SET_RESOURCE` packet at `registerBase + index * 7`, with the physical
  address, size-minus-one, and resource flags. This makes PM4 resource-state
  loss a strong lead, not yet a proven root cause: the captured trace has not
  established whether the failing list actually contains the needed slot-0
  descriptor.

## Next diagnostic, before a fix

1. Add a narrow PM4 trace for `IT_SET_RESOURCE` in patched display lists.
   Decode the register base and each 7-register resource descriptor using
   Cemu's register definitions; print only pixel uniform-block registers and
   their address/size words.
2. Determine whether the target list contains a descriptor for slot 0 and
   whether its address maps to the expected guest memory. Compare it with
   neighboring slot 7/8/9 descriptors and the `GX2SetPixelUniformBlock` HLE
   calls.
3. Trace the active uniform mode at the exact draw, not only at shader-bind
   calls. Establish whether the synthetic object's mode 0 is incorrectly
   overwriting a guest-set mode 1.
4. Only after those checks, implement the smallest state update needed for the
   demonstrated descriptor/mode mismatch; rebuild and do one targeted log
   run. Screenshots are not the priority for this diagnostic.

## Relevant source and docs

- Cemu GX2 implementation: [`GX2_shader_legacy.cpp`](https://github.com/cemu-project/Cemu/blob/main/src/Cafe/OS/libs/gx2/GX2_shader_legacy.cpp), especially `_GX2SubmitUniformBlock` and `GX2SetPixelUniformBlock`.
- The same source shows shader program state is submitted as PM4 context-register packets, separate from uniform resources.
- Local parser and synthetic shader construction: `nWiiURuntime/src/gx2_runtime.cpp`, `apply_patched_shader_list`.
- Uniform-bank decode and GLSL constant access: `nWiiURuntime/src/latte_shader.cpp`.
- Renderer uniform block lookup and fallback detail: `nWiiURuntime/include/runtime/wwhd_renderer.h`.
- Diagnostic log: `/tmp/colorsplash-uniform-block-diagnostic.log`.
- Captured synthetic shader object: `/tmp/colorsplash-uniform-shaders/ps_object_6001EA20.bin`.

## Important caveats

Do not conclude yet that the guest block was corrupted or that increasing
memory fixes this rendering issue. The log points to missing GPU resource
state or incorrect mode propagation. Also do not assume that every PM4 shader
display list owns its uniform bindings; GX2 HLE API calls and display-list
state may both contribute. Preserve the existing broad diagnostics and limit
the next game run to the first failing draw window.
