# Fountain renderer implementation

The faster index hash improved sustained performance in both matched windows.
The geometry key change and exact PM4 decode cache were evaluated independently.

| Candidate | FPS in the two candidate windows | Mean frame time vs. adjacent controls | p95 vs. adjacent controls |
| --- | --- | --- | --- |
| XXH3-128 index hash | 24.105 / 23.951 | −1.148 / −0.944 ms | −0.306 / −1.301 ms |
| Geometry-only key | 23.466 / 23.541 | −0.041 / −0.030 ms | −0.558 / −0.522 ms |
| Exact PM4 decode cache | 23.878 / 23.787 | −1.468 / −1.165 ms | −2.274 / −1.938 ms |

Neighboring controls use the mean of the control immediately before and
after each candidate. The two hash windows were bracketed by controls at
23.448 / 23.463 and 23.468 / 23.376 FPS. Hash p99 improved by 3.26 and 4.17 ms.
Their p95 frame times were 45.74 and 45.06 ms. Virtually all fountain frames
still take longer than 34 ms.

The PM4 differences are sensitive to one focused control with a 216.68 ms
stall. That control remains in the data. Compared with the nearby 23.424 and
23.582 FPS controls on either side of the PM4 sequence, the candidate ran
about 0.20–0.45 FPS faster. Its second p99 is 0.22 ms slower than the mean of
the matched controls. Keep PM4 experimental until another controlled run
replicates the gain. The geometry-only key shows little change in throughput.
It preserved the original checked reads so malformed descriptor faults still
occur at the same point. The separate repeated-descriptor work remains open.

The trial used one binary, 20-second windows and 8-second settling periods.
It tested hash, geometry and PM4 in both orders with synchronous rendering,
resident geometry, deferred MetalFX, 4 ms grace, validated shaders, and full
wall-clock audio. Same-camera play was verified at the fountain entrance
before the windows. Of 14 windows, 13 were valid. One control lost game
focus and was rerun. All other stalls remain in the comparisons.

Live verification compared 60,458 draws with the faster hash, 167,780 draws
with the geometry-only key, and 163,840 cached PM4 decodes against the pure
decoder. No mismatches were recorded. The 160 synthetic length/alignment cases
covered mutations, length and metadata changes, and identical bytes at
different addresses under AddressSanitizer and UndefinedBehaviorSanitizer.
The standalone hash build repeated those checks with the Apple silicon profile
default and an explicit zero override. The existing GX2 runtime and geometry
tests passed. The scan conversion test was built and run standalone because its
CTest binary was absent in the preexisting build directory.

The hash changes only the prepared geometry cache's local key. It keeps both
XXH3-128 halves, the byte count and a tag in the key, along with the existing
draw metadata. Checked input reads, source-span validation and cache lifetime
rules remain in place. The BSD-licensed single header is pinned at xxHash 0.8.3.


## Standalone build and route

The Apple silicon `color-splash-fast` profile now selects the faster hash.
Set `NWIIU_PREP_INDEX_HASH=0` to switch back. The existing winner bundle and
default native executable are preserved. A signed playable build with its
own save directory is at
`~/Library/Application Support/nWiiURecomp/playtests/renderer-replay-research-2026-12-04/hash-release/Color Splash Index Hash.app`.

The clean build averaged **24.633 FPS** (40.597 ms mean, 46.140 ms p95)
at the confirmed fountain entrance over 500 focused frames. It completed the
scripted walk into the visually confirmed yellow-building waterfront and
averaged **29.940 FPS** there (33.401 ms mean, 33.540 ms p95) over 300 focused
frames. The 30 FPS target still requires further fountain work. The separate
route windows describe the two scenes. The matched trial windows establish
the gain.

The local evidence root is
`~/Library/Application Support/nWiiURecomp/playtests/renderer-replay-research-2026-12-04/`.
`implementation/trial1/fountain-comparison.json` contains the complete paired
window results and exclusions. The standalone build provenance, route log,
visual confirmation and frame-time summaries are under `hash-release/`.
Both game processes exited normally.
