# SplashComp licensing and attribution

SplashComp descends from nWiiURecomp, which originated with Volodymyr Vovchok
(BlackLine Interactive). This Color Splash branch also includes work by
computerguy526, Kavsta, and other contributors listed in the Git history.

## Current project-wide license

The root [LICENSE](../LICENSE) is titled **Custom License (Modified MIT with
Commercial Restrictions)** and retains the inherited terms and attribution.
Those terms permit personal, educational and other non-commercial use subject
to their conditions. Commercial use requires a separate prior written
agreement with the copyright holder. The license also sets attribution,
redistribution and AI-training conditions. Read the full text before use or
redistribution.

## Proposed MPL 2.0 transition

The project-wide terms remain the root [LICENSE](../LICENSE). The repository
also includes the [MPL 2.0 text](../LICENSES/MPL-2.0.txt) for a proposed
transition. The transition requires permission from BlackLine Interactive
and from rights holders whose existing grants are insufficient for subsequent
and imported contributions. Preserve third-party notices and confirm those
grants before applying new terms. If distributing executables under a future
MPL grant, identify where to obtain the corresponding source for that exact
revision. See
[Mozilla's MPL FAQ](https://www.mozilla.org/en-US/MPL/2.0/FAQ/).

## Third-party material

| Material | Notice |
| --- | --- |
| SDL 3, including the patched SDL used for faster MetalFX presentation | [SDL zlib license and patch notes](../tools/sdl-patched/LICENSE.txt) |
| xxHash | [BSD 2-Clause notice in the vendored header](../nWiiURuntime/include/runtime/third_party/xxhash.h) |
| LZMA SDK 9.20 decoder | [Igor Pavlov's public-domain notice in the decoder header](../nWiiURuntime/third_party/lzma920/LzmaDec.h) |
| ZArchive | [MIT No Attribution](../nWiiURuntime/third_party/zarchive/LICENSE) |
| Inter in nWiiUStudio | [SIL Open Font License 1.1](../LICENSES/Inter-OFL.txt) |
| DejaVu Sans Mono in nWiiUStudio | [Bitstream Vera and DejaVu notices](../LICENSES/DejaVu.txt) |

The normal build links to locally installed OpenSSL, zlib, shaderc,
SPIRV-Cross and SDL. SPIRV-Tools enables optional shader optimization, and
zstd enables WUA support. The [ZArchive notes](../nWiiURuntime/third_party/zarchive/README-nwiiu.txt)
describe the local reader changes and the public-domain SHA-256 implementation.
A future binary distribution should also include the applicable notices for
the exact dependencies it bundles. The separate local Cemu port and the
RWUG homebrew run outside the standalone runner. The main build keeps the
Studio prototype and its separately fetched dependencies disabled.

The release review still needs to confirm permission for the project and
Studio images, the provenance of the Studio import, and the scope of the
generated shader metadata. Nintendo's game, artwork, firmware and fonts have
their own rights. Each player supplies their own game files, which the runner
uses during local builds.
