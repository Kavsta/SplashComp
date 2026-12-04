# Larger FPS targets: draw costs, presentation and asynchronous surfaces

2026-12-02, local `ed6b645` safety checkout plus the preserved uncommitted
music/runtime changes. The user redirected priority from the small audio cost
to larger gameplay FPS improvements. Stable 30 FPS remains unresolved. None of
the candidates in this report is promoted into production.

## Measurement boundary

Tests use Metal, `color-splash-fast`, `NWIIU_SHADER_OPTIMIZE=1`, cap 30,
cooperative execution (`NWIIU_HOST_THREADS=0`) and repaired real-time audio.
The music and Mute/Unmute changes remain intact. Each run starts with a fresh
copy of the post-fountain seed, enters Port Prisma from the map and visually
confirms Mario beside the coloured save block. The route is S for 1.33 seconds,
then D for 2 seconds once, ending at the left fountain entrance with the tree,
flat Toad, steps, HP 50 and five coins. Title/map throughput is not gameplay
acceptance evidence.

Accepted windows settle for eight seconds, then collect twenty seconds of
`PACE-STATS flips/s` reports. These are swap/flip throughput measurements, not
proof that every presented picture is unique. Windows with focus changes,
input, mode changes, shader compilation, heavy diagnostics or faults are
rejected. Separate profiling and pixel comparisons occur outside FPS windows.
Absolute rates from different apps/sessions are not a larger historical A/B
gain. There is no artificial low-FPS throttle in these tests.

## Exclusive draw costs

A private probe subtracts nested scopes and bounds reporting. Its clean,
full-audio fountain baseline is 17.580 FPS. A separate instrumented window
gives these median wall costs per frame across twelve reports:

| Scope | ms/frame |
| --- | ---: |
| Backend setup and draw recording | 3.739 |
| Geometry preparation | 3.013 |
| GX2 replay excluding nested scopes | 2.998 |
| Texture preparation | 2.618 |
| Flush encoding | 2.050 |
| Flush uploads | 1.338 |
| Uniform preparation | 1.245 |
| Shader selection/setup | 0.947 |
| Patched shader-list synthesis | 0.933 |
| Raw state application | 0.549 |
| Targets and samplers | 0.469 |
| Raw PM4 reading/decoding | 0.465 |

About 1,210 draws and ten batches occur per frame. These are instrumented,
partially covering CPU wall scopes, not guaranteed recoverable milliseconds.
Do not add them to the earlier GPU-active timeline or count nested totals
again. This strengthens the case for reducing repeated structural preparation
and backend work beyond the already-neutral typed-command ABI experiment.

## GPU-only MetalFX input: output matches, FPS does not improve

The renderer already contains a GPU-input presentation path, but stock SDL
does not expose the Metal handles it requires. The existing repository SDL
patch was built locally against official SDL 3.4.20. The downloaded archive
SHA-256 is `f3bb06f55bed9557227a700af2ea62e49497ebdf58037732a731a5fb3ef8581f`.
No GitHub access was used. The protected working app and system SDL were not
replaced.

The SDL Metal-handle test passes. Existing MetalFX GPU-input/CPU-input tests
pass, including zero differing bytes at sharpening 0 and 0.3. Four same-source
fountain frames compare 14,745,600 output bytes each: zero differing bytes,
maximum error zero. These are bounded frame comparisons, not whole-game proof.

On one patched-SDL app, CPU/GPU/CPU/GPU/CPU input windows measure
**16.930 / 17.170 / 17.220 / 17.060 / 17.350 FPS**. Every window is clean on its
first attempt. Separate presentation scopes measure about 3.014 ms CPU input
plus 0.768 ms scan resolution versus 3.832 ms GPU input. Removing the explicit
CPU round trip moves the wait instead of demonstrating a frame-rate gain.
Keep this experiment private; do not advertise it as an FPS fix.

## Isolated async renderer control exposes a different slow path

The original repaired executable, SHA-256
`842210c60e6e6bfd954359932d48d7a73cbe66cdcd69d38ab390bb41d7cfbe28`, was tested
with only `NWIIU_ASYNC_RENDER=1`, keeping host threads at zero. Earlier probes
changed both settings, so they did not isolate this path.

Confirmed fountain baseline / existing vertex reuse / baseline gives
**10.085 / 10.190 / 9.480 FPS**. That is a regression against normal rendering,
not an optimization result. Snapshots report roughly 2.4 GB/s while the main
renderer reports only about 0.24 seconds busy per second. A bounded 256-draw
capture copies 56,721,408 bytes; descriptors and samplers alone account for
17,809,408 and 11,173,888 exclusive bytes. Four-KiB padding is substantial.

An existing opt-in bundle (`SNAPSHOT_SMALL_BLOCKS`, `SNAPSHOT_LOOKUP_CACHE`,
`CAPTURE_VTX_RANGE`, `SHARED_SHADER_CAPTURE`, `TEX_SAMPLE_CACHE`, all with the
`NWIIU_` prefix) lowers reported snapshot traffic to about 450–460 MB/s.
The two attempted FPS windows were rejected for focus changes; their
10.65/10.80 medians are not accepted performance evidence. Default and
small-block/lookup async-render regression tests pass. Reported byte traffic
excludes reused ownership and validation reads.

A separate three-second sample shows the main thread mostly waiting. The
guest worker also spends substantial sampled work in GX2 handlers,
`surface_pixel_offset` / `latte::micro_pixel_index`, display-list replay and
capture. Copy traffic alone does not explain the slowdown.

Source evidence identifies a concrete difference: `Gx2Runtime::surface_op`
rejects every surface hook in async mode. `GX2CopySurface`, depth conversion
and clears therefore fall back to tiled guest-RAM work rather than using the
GPU-resident shortcuts available in normal mode. The guard protects GPU thread
ownership; removing it and calling GPU helpers on the guest thread is unsafe.

## Private ordered GPU surface-request proof

A separate prototype retains the guard for ordinary hooks. An explicit marked
hook is installed only with `NWIIU_ASYNC_GPU_SURFACES=1` and host threads zero.
The guest enqueues eligible surface requests in the existing draw FIFO, with
owned descriptor snapshots, and waits on the existing condition variable.
The renderer's owner thread invokes the original GPU helper after prior
commands. Unsupported requests return false to the original checked CPU
fallback. Invalidation/readback retains its original async policy. Main-thread
callers decline rather than waiting on themselves; queued errors wake the
waiting producer. The prototype asserts GPU owner identity at execution.

Twenty-five routing/fallback cases and a freshly compiled full GX2 runtime
regression executable pass. Runtime layouts remain exactly
13,912 / 97,560 / 101,184 bytes for Gx2Runtime / CafeRuntime / Machine. Only
private main/GX2 objects are rebuilt; production exports and source stay
unchanged. An initial attempt using an old test object crashed from stale
header layout; its log is retained, and fresh compilation resolved it before
the game test. Do not reuse that stale test object.

The prototype reaches title, map, the save block and the fountain. Last bounded
request report records 61,922 requests, 61,204 handled, `owner_ok=1`; the
11,361 ms cumulative wait is queue latency, not exclusive CPU time. Startup
snapshot misses total 923,136 and do not increase through the fountain windows.
No guest fault, arena exhaustion or owner-thread error is observed. SIGTERM
shutdown exits normally, zero. These checks do not establish pixel equivalence,
general snapshot completeness, long-play safety, all error paths or safe
multi-host-thread use.

| Same-camera control | Median FPS |
| --- | ---: |
| Original executable, normal rendering | 17.810 |
| Async prototype, GPU requests on | 16.380 |
| Same prototype, original RAM fallback | 10.805 |
| Same prototype, GPU requests on again | 16.760 |
| Original executable, normal rendering restored | 17.980 |

All five windows are accepted on the first attempt. This supports a large cost
from losing GPU surface shortcuts in async mode. It **does not beat normal
rendering**, so none of the new prototype is applied to the working build.
A second normal-rendering run confirms 17.980 FPS at the fountain. It remains
running at this snapshot; check the current handoff and persistent checkpoint
for process identity before acting.

A separate three-second prototype sample still shows the main thread waiting
for about 864 of 1,330 observations. On the guest worker, nearest named scopes
include executor/generated work (637), surface-request waiting (91), snapshot
finalization (80), GX2 handlers (79), content signatures (60) and capture (38).
These counts include descendants where no nearer named scope exists; they
are not exclusive CPU milliseconds or directly comparable absolute workloads
between differently paced samples.

## Next work and preservation

Use the normal renderer as the working baseline. The next broad target is
repeated geometry/texture/shader/uniform preparation and backend setup:
measure reuse and complete dynamic dependencies for a bounded draw recipe,
preserving actual shader bytes, uniforms, resource identity, raster/target
state and fault behavior. Prototype against normal rendering first. Do not
simply widen command counts or repeat an unchanged GPU-input experiment.

Async overlap remains a research option, requiring reduced producer capture
cost and careful surface ordering/ownership. Before any integration, add
dedicated FIFO/error/shutdown protocol tests, full-rendering comparisons,
movement/transitions and cache-pressure coverage. A gain against the regressed
async control alone does not pass acceptance; it must beat normal rendering
with full repaired audio at the confirmed camera.

All pre-existing authored files and the protected app matched their starting
hashes before these documentation changes. No production source changes,
GitHub access, fetch, merge, commit or push occurred. Movie work stays deferred.
Scripts, private headers/apps, hashes, logs and profiles are retained outside
Git in `~/Library/Application Support/nWiiURecomp/playtests/larger-fps-2026-12-02/`.
Read `CONTINUE.md` there. Historical manifests retain original temporary paths;
local launch scripts resolve their new checkpoint directory. No game dump or
keys are added to Git.
