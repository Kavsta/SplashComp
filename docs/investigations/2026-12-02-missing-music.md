# Missing background music: auxiliary routing is discarded

Investigation on 2026-12-02, source `ed6b645`, branch
`codex/color-splash-safety-2026-12-01`. No remote operations or behavior fix.

## Recheck against the current revision

Reviewed the current handoff, TODO and 43 local commits selected with
`git log --since=2026-11-30T09:00:00+11:00` (Monday 9am Sydney).
These include the integrated friend work and the latest safety/renderer work.
The AX music implementation in `cafe_runtime.cpp` / `cafe_runtime.h` has no
commits in this interval. The filesystem diff adds timing scopes, rather than
changing music loading. H.264 prewarm and rendering changes do not constitute
an AAC background-music fix. The earlier music report was treated as unverified
until the fresh checks below.

Initially launched the supplied current prepared-replay app with shader
optimization off. The user stopped that test to clarify the intended build.
It exited normally. After clarification, rebuilt the runtime and compiled the
canonical generated `main.cpp` against current headers, then linked a separate
app using the existing generated shard objects and current runtime. This is the
same limited canonical-build route documented in the prior handoff; no full
shard rebuild or usual-app replacement. Source identity and compile/link commands
are recorded locally. Repeated checks used **`NWIIU_SHADER_OPTIMIZE=1`**, Metal,
`color-splash-fast`, 30 FPS cap, real SDL audio (no dummy driver), warm shader
cache, copied save data and no experimental replay controller. Logs confirm
shader optimization applications. Focus/frame rates are not acceptance evidence
for this music investigation.

## What was verified

- A renderer frame confirms the animated title / A-button prompt.
- Title music file `sound/stream/BGM_SYS_Title_aac.aac` opens successfully and a
  262,144-byte read succeeds. Playback requests start two looping PCM16 voices
  (`0x01012000`, `0x01012058`) at volume 40869 and ratio `0x18000`.
- Additional bounded diagnostics observe nonzero decoded PCM before routing,
  e.g. peaks 224/112 initially, with guest streaming buffers changing over time.
  This establishes that loading, playback requests and production of decoded
  samples all reach the AX mixer; it is not an unsupported AAC-format silence
  in this sampled title path.
- While idle at title, `AUDIO_MIX`, `AUDIO_CAPTURE` and `AUDIO_POP` all report
  zero output. This is silence in runtime output, before SDL/device playback.
  Nonzero sound-effect voices/output establish that the output is not globally
  muted. Audible quality has not been independently certified.
- A renderer frame confirms world map, then controllable gameplay at the saved
  Blue Area save block. The world-map track `BGM_SYS_WorldMap1_aac.aac` and
  gameplay `BGM_FLD_TN_Fukeiki_aac.aac` load. Their looping PCM music voices
  likewise have nonzero source peaks and volume but zero retained main routing.
  Examples include world-map peaks 2599/1626 at volume 33438 and gameplay
  peaks 1137/3382 at volume 26751. Mixed gameplay output can be nonzero from
  ambience/effects; aggregate nonzero output alone does not prove music works.
  Other areas/tracks and movie music have not been tested here.

## Located failure

The title left voice sends `0x8000` at mix-table offset `+0x0C`, and its right
voice sends `0x8000` at `+0x1C`. Main gains at `+0x00` / `+0x10` are zero.
The world-map/gameplay music uses the same auxiliary route. The mix table is
four volume/delta bus pairs per channel: bus 0 is main, bus 3 is Aux C.
The [RetroArch Wii U AX header](https://raw.libretro.com/doxygen/a07064_source.html)
provides the independent four-bus layout and PCM16 format definition;
[its device header](https://raw.libretro.com/doxygen/a07052.html) declares the
two-argument auxiliary callback API. No GitHub repository was accessed.

In `CafeRuntime`:

1. `AXSetVoiceDeviceMix` retains only the two main gains, ignoring all auxiliary
   sends (and the routing deltas). Its diagnostic field called `bus` is actually
   the device ID argument, not the bus index inside the mix table.
2. `mix_audio_frame()` decodes the music, then multiplies it only by those zero
   main gains. Thus its entire contribution is lost at mixing/routing.
3. The game registers Aux C index 2 for TV: callback `0x026DB378`, user argument
   2, via LR `0x026DB99C`. It also sets that bus return volume to `0x8000`
   via LR `0x026DB92C`. DRC Aux C registers the same callback with argument 5;
   Aux B registrations are also present.
4. `AXRegisterAuxCallback` stores callbacks for sndcore2, but nothing processes
   or queues `aux_callbacks_`. `AXSetAuxReturnVolume` is a success stub.
   `service_audio_frame()` queues frame/app/final-mix callbacks only.

This is a concrete runtime omission that explains the sampled missing music.
The producer buffers are nonzero and the requested audible route is discarded.
An auxiliary path is required, including bus accumulation, the registered guest
callback, return gain and final mixing. Redirecting Aux C directly to main would
bypass that callback and would not implement the requested routing semantics.
The callback's internal processing and exact AX auxiliary buffer ABI/order still
need to be mapped before implementing the fix.

## Scope and next work

Added **opt-in diagnostics only** under `NWIIU_MUSIC_TRACE=1`:
`MUSIC-ROUTE` prints bounded routing tables alongside existing audio traces;
`MUSIC-SOURCE` reports pre-gain decoded peaks separately from retained gains;
`MUSIC-CALL` reports bounded auxiliary/final callback setup and return gains.
`NWIIU_AUDIO_TRACE=1` is also needed for routing-table lines. No PCM/assets are
written by these diagnostics, and no callback/mixer behavior is changed.

Next implement/test the missing auxiliary route with the actual guest callback
ABI and sequencing. Preserve isolated stereo/main-route tests and add music-like
Aux C-only cases, return gain/mute, two callback arguments, callback completion
before final mix and reset/lifetime coverage. `Machine::queue_callback` currently
provides only one argument; do not call guest code directly from the mixer or
borrow an unsafe context to work around that. Validate title, world map and the
same save-block gameplay again with real output. This work is separate from
choppy audio, underruns, callback pacing and FPS; no causal link with those
symptoms has been established by this investigation.

## Local evidence and validation

Artifacts remain outside Git:

- `/private/tmp/colorsplash-music-optimized-20261202/`: canonical current-source
  build manifest, baseline log and renderer title/map/gameplay frames.
- `/private/tmp/colorsplash-music-diagnostic-20261202/`: first bounded source and
  route traces, copied save and frames.
- `/private/tmp/colorsplash-music-auxtrace-20261202/`: callback/return setup trace.
- `/private/tmp/colorsplash-music-20261202/changes-since-monday.txt`: local change
  inventory (not a remote query).
- Build logs `/private/tmp/colorsplash-music-{runtime,diagnostic}-build*.log`.

Runtime/canonical diagnostic builds and `cafe_runtime_test` pass. All three optimized test games stopped normally after requested SIGTERM,
exit 0 (PIDs 30729, 30932 and 31109); no missing HLE import or logged guest fault.
The runner labels this graceful stop `instruction_budget`, although the requested
1e15 limit was not exhausted. No game remains running. Diagnostic tracing is not an FPS comparison. No commits,
fetches, merges or pushes were performed. Existing app and original saves remain
preserved; generated executables, frames, logs and game data stay out of Git.
