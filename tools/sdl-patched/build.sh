#!/bin/bash
# pm-mfx: vendored SDL 3.4.20 + 0001-gpu-metal-native-handles.patch (macOS).
#
# Why: stock SDL_GPU exposes no Metal handles, so the MetalFX present must copy
# the frame through the CPU. The patch (one file, src/gpu/metal/SDL_gpu_metal.m,
# no new exported symbols, ABI unchanged) adds three pointer properties to
# SDL_GetGPUDeviceProperties() on the Metal driver:
#   SDL.gpu.device.metal.device             id<MTLDevice>        (borrowed)
#   SDL.gpu.device.metal.command_queue      id<MTLCommandQueue>  (borrowed)
#   SDL.gpu.device.metal.texture_handle_fn  void *(*)(SDL_GPUTexture *) -> id<MTLTexture>
# The runtime probes these at startup; with a stock SDL they are absent and the
# MetalFX path falls back (NWIIU_UPSCALE_ZEROCOPY=1 IOSurface ring, else copy).
# Consumer: NWIIU_UPSCALE_GPU_INPUT=1 (default off) shares the MTLDevice/queue
# with MetalFX and reads the TV target directly (no 1x readback/encode/upload).
# Check: NWIIU_EXPECT_SDL_PATCH=1 sdl_metal_handles_test (built against it).
# Note: SDL_GPU needs SDL_INIT_VIDEO even for an offscreen device.
# License: SDL is zlib-licensed; tools/sdl-patched/LICENSE.txt is SDL 3.4.20's
# LICENSE.txt, unchanged. The patch is plainly marked in the source (zlib
# clause 2) and changes only SDL_gpu_metal.m. cspresent 2026-12-04: the
# GPU-input + DEFER present needs no further SDL change.
#
# usage: tools/sdl-patched/build.sh [prefix]   (default: third_party/sdl3-patched)
# then:  cmake ... -DSDL3_DIR=<prefix>/lib/cmake/SDL3
#        (the generated native runner's find_package(SDL3) picks it up; check the
#         startup line "SDL-METAL-HANDLES patched=1")
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
PREFIX=${1:-$ROOT/third_party/sdl3-patched}
VER=3.4.20
SHA=f3bb06f55bed9557227a700af2ea62e49497ebdf58037732a731a5fb3ef8581f
WORK=${WORK:-$ROOT/build/sdl3-patched-src}
mkdir -p "$WORK"
cd "$WORK"
TGZ=SDL3-$VER.tar.gz
[ -f $TGZ ] || curl -sSfL -o $TGZ https://github.com/libsdl-org/SDL/releases/download/release-$VER/$TGZ
echo "$SHA  $TGZ" | shasum -a 256 -c -
rm -rf SDL3-$VER && tar xzf $TGZ
(cd SDL3-$VER && patch -p1 < "$HERE/0001-gpu-metal-native-handles.patch")
cmake -S SDL3-$VER -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$PREFIX" \
      -DSDL_SHARED=ON -DSDL_STATIC=OFF -DSDL_TESTS=OFF -DSDL_EXAMPLES=OFF
cmake --build build -j"${J:-6}"
cmake --install build
echo "patched SDL $VER installed to $PREFIX"
