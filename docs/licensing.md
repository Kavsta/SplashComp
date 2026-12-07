# Licensing and attribution

nWiiURecomp originated with Volodymyr Vovchok (BlackLine Interactive). This
Color Splash branch also includes work by computerguy526, Kavsta, and other
contributors listed in the Git history.

## Project license and proposed MPL 2.0 transition

The root [LICENSE](../LICENSE) restores the inherited custom license text
from the project's initial source history, commit
`30c2b58d55df80db24863cdc9f6d8e4d1e1ee54d`. The integration at
`5516c11` replaced that text with a 404 placeholder. The restored notice
includes the original attribution and restricts commercial use and
redistribution under less restrictive terms.

The proposed release license is the
[Mozilla Public License 2.0](../LICENSES/MPL-2.0.txt). Adoption requires
permission from BlackLine Interactive and from the rightsholders of
subsequent and imported contributions where existing grants do not cover
the transition. Preserve third-party notices and apply MPL notices to
the covered source only after confirming those grants. If publishing
executables under the MPL, identify where to obtain the corresponding
source for that exact revision. See [Mozilla's MPL FAQ](https://www.mozilla.org/en-US/MPL/2.0/FAQ/).

## Third-party material

| Material | Notice |
| --- | --- |
| SDL 3, including the patched SDL used for faster MetalFX presentation | [SDL zlib license and patch notes](../tools/sdl-patched/LICENSE.txt) |
| xxHash | [BSD 2-Clause notice in the vendored header](../nWiiURuntime/include/runtime/third_party/xxhash.h) |
| LZMA SDK 9.20 decoder | [Igor Pavlov's public-domain notice in the decoder header](../nWiiURuntime/third_party/lzma920/LzmaDec.h) |
| Inter in nWiiUStudio | [SIL Open Font License 1.1](../LICENSES/Inter-OFL.txt) |
| DejaVu Sans Mono in nWiiUStudio | [Bitstream Vera and DejaVu notices](../LICENSES/DejaVu.txt) |

The normal build links to locally installed OpenSSL, zlib, shaderc,
SPIRV-Cross and SDL. SPIRV-Tools enables optional shader optimization.
A future binary distribution should also include the applicable notices for
the exact dependencies it bundles. The separate local Cemu port and the
RWUG homebrew run outside the standalone runner. The main build keeps the
Studio prototype and its separately fetched dependencies disabled.

The release review still needs to confirm permission for the project and
Studio logos, the provenance of the Studio import, and the scope of the
generated shader metadata. Nintendo's game, artwork, firmware and fonts
have their own rights. Each player supplies their own game files. The
runner does not need a bundled copy of those files.
