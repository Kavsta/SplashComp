# Focused fountain audio-cost comparison

Measured 2026-12-02 after resuming the saved sleep checkpoint. Source base is
`ed6b645` plus the preserved uncommitted music work. No source behavior change,
rebuild, commit or remote operation was made during this comparison.

## Outcome

The full real-time audio path holds approximately **18.3–18.4 FPS** in the
user-confirmed stationary fountain camera. Changing just the clock back to
swap-based audio supply yields **19.92 FPS** in one clean window, a difference
of about 1.5 FPS / 8% relative to that control. This supports a measurable cost
from supplying audio in real time; the observed larger drop to 13 FPS was not
reproduced in these windows and remains a valid unresolved earlier report.

Disabling auxiliary callbacks/returns gives 18.645 FPS, close to the full-audio
controls with overlapping ranges. It does not recover 20 FPS. Do not remove the
new auxiliary callback path to claim the clock-related difference as a gain:
that diagnostic removes the music contribution and is not a playable fix.

## Controls and measurements

Preserved app SHA-256:
`5cbfa19f1a32af7a31b87b56bc86a70fd0d88ec0d56c1878398a86d50ca54667`.
Verified before launch. Exact launcher flags and copied save path are in the
local `live.json`.

- Metal, `color-splash-fast`, `NWIIU_SHADER_OPTIMIZE=1`, warm cache and held
  prewarm; explicit synchronous shaders, host threads 0 and async rendering 0.
- 30 FPS cap; no reduced rendering, native-region sidecar or GPU staging probe.
- Real SDL output. Mute button remains available, changing host gain only.
- `NWIIU_AUDIO_WALL_CLOCK=1` except while the controller selects `swap-clock`.
- Heavy audio/FS/CPU traces and frame dumps off during presented-rate windows.
- User navigated manually, confirmed Ready at the same fountain camera, then
  stayed focused and idle. No scripted inputs were used.
- Eight seconds of warmup after every mode choice; 20-second measurement windows.
  All five windows passed focus/input/compile/mode-change checks and contained
  no logged guest fault or arena exhaustion.

| Mode, in order | Median presented FPS | Min–max report | Valid |
| --- | ---: | ---: | --- |
| Full audio / host clock | 18.430 | 17.73–19.02 | yes |
| No auxiliary callbacks/returns | 18.645 | 17.70–19.29 | yes |
| Full audio / host clock | 18.295 | 16.78–18.71 | yes |
| Full audio / swap clock | 19.920 | 19.30–20.02 | yes |
| Full audio / host clock | 18.385 | 17.41–18.94 | yes |

Only one swap-clock window and one no-aux window were collected. The three full
controls bracket them and stay close, but these are not a whole-game result or
an exact statistical attribution of every lost frame. No 30 FPS claim.
The old swap-based supply has already measured too little audio below target
FPS (7.56 audio seconds / 12.001 host seconds). Its higher frame rate is bought
partly by doing less audio work; it is not a correct real-time-audio optimization.
The host-clock supply measured 11.88 / 12.001 in the preceding run. That was a
separate supply observation, not part of this FPS sequence.

## Separate CPU profiles

After the clean windows, three 3-second `sample` captures were taken in
`audio / swap-clock / audio` order after six seconds warmup each. No focus or
input changes were logged over those profiles. Instrumented frame-rate readings
are excluded from the clean FPS comparison above.

Exclusive observations were grouped by named stack ancestry, with each main
observation counted once. These are statistical shares, not recoverable frame
milliseconds; selected graphics scopes are not a complete graphics budget.

| Scope | Audio 1, 1512 observations | Swap clock, 1786 | Audio 2, 1819 |
| --- | ---: | ---: | ---: |
| Host mix/finalize/capture | 1.1% | 0.4% | 1.3% |
| Suspected codec shards 2735/2736 | 4.0% | 1.9% | 3.6% |
| Other generated paths | 41.0% | 38.0% | 40.4% |
| Selected graphics scopes | 34.6% | 37.5% | 35.2% |

Two profile leads deserve further attribution:

- `block_2385.cpp` increases in the real-time mode. This file contains registered
  final callbacks `0x025BD190` / `0x025BD464` and the already-known numerical loop
  at `0x025BD28C`. That loop uses floating-point history/coefficient arithmetic
  and clamps/stores samples; its complete semantic role still needs confirmation.
  Do not assign the whole shard's cost to that single loop. Named `recomp_025BD28C`
  leaves also increase, but are a small sampled share.
- Shards 2734–2736 begin around `0x0267F1A4..0x026807D0`, overlapping the earlier
  table-driven routine suspected to be codec work. Its sampled share rises with
  real-time supply. This is correlated source evidence, not a proved symbol name
  or authorization to replace the decoder blindly.

These profiles support investigating guest audio processing and callback
frequency before another host memcpy/cache change. The host mixer is measurable
but small in these captures. Auxiliary dispatch alone did not account for the
reported 13 FPS. No broad scheduling, priority, decode or render change is justified
from this comparison alone.

## Next steps and live state

1. Keep the clock option opt-in. Stable 30 FPS and complete audio quality remain
   unresolved; deep/tuba-like notes and intermittent glitches were not diagnosed
   by this cost comparison.
2. Attribute the expensive guest audio/final-mix routines by callback and exclusive
   cost, preserving correct sample consumption/cadence. Any candidate must run
   the same work correctly rather than achieve FPS by starving or muting music.
3. Recheck the earlier 13 FPS scenario only with its actual camera/settings and
   clean focus, if it returns. Do not dismiss it or declare the whole regression
   fixed because today's camera holds around 18 FPS.

Controller restored to **`audio`** after both experiments. Game PID **36769** is
left running with keyboard controls; no scripted input and no timeout. The user
has been told the measurement is finished and they may move again. No guest
fault or arena exhaustion is logged. Original app/save data remain preserved.

Local-only artifacts under
`~/Library/Application Support/nWiiURecomp/playtests/audio-fps-2026-12-02/`:

- `comparison-20261202-075016.json`: all raw one-second presented-rate reports,
  log offsets and validation fields; complete, restored mode audio.
- `game-20261202-074845.log` and `live.json`: run evidence and exact launch flags.
- `profiles-20261202-075251/`: three CPU samples, manifest, exclusive category
  summary and generated-scope deltas.
- `compare.py`, `profile_modes.py`, `summarize_profiles.py`: local reproduction
  helpers. Do not run the comparison until a stationary scene is confirmed.

Raw logs/samples/builds/saves stay outside Git. Only authored report/handoff/TODO
updates belong to this investigation. No implementation tests were rerun for
this documentation-only continuation; preserved build checks are in the earlier
[implementation report](2026-12-02-auxiliary-music-fix.md).
