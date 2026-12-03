# Auxiliary music playback and host mute control

Later update: [the title stream-handoff repair](2026-12-02-title-music-stream-handoff.md)
removes repeated old PCM fragments. The user reports perfect title sound, with
12-second stereo/reference/output cross-validation. Earlier map/gameplay
distortion reports below still need rechecking on that repair.

Work on 2026-12-02, based on `ed6b645` in the safety checkout. Builds use the
canonical generated main/current runtime and existing title shard objects; no
full shard rebuild, remote operation, commit or original-save modification.
Read [the original diagnosis](2026-12-02-missing-music.md) for the before state.

## Implemented path

- Retain per-device/instance/channel main and Aux A/B/C send gains and deltas.
  Decode each voice once per frame, then distribute samples to the selected
  buses. TV and both DRC instances have independent routing.
- Provide owned guest scratch at `0x01020000..0x01029000`, separate from the
  existing Cafe system allocation, voice records and final buffers. Each
  auxiliary bus has a planar s32 pointer table, sample planes and shape data.
- Queue frame preparation, registered auxiliary callbacks and final callbacks
  as ordered scheduler operations. Reuse of scratch happens after the preceding
  frame's guest callbacks complete, even when several audio frames are queued
  before any executes. No direct guest call or new worker thread is used.
- Apply return gains only after a registered auxiliary callback completes,
  then add the processed returns to main and clamp for final output. Capture
  happens after the guest final-mix callback. Missing final callbacks still
  produce output through a scheduler boundary.
- Reset epochs discard old queued audio work. Unregistered/replaced auxiliary
  callbacks are not called with stale function/user data, and their unprocessed
  sends are not returned to main. Guest registers are restored after borrowing
  the normal callback context.

## ABI correction: three arguments

The prior report quoted a header declaring two auxiliary arguments. The actual
Color Splash callback at `0x026DB378` preserves **r5** at `0x026DB390` and reads
its u32 channel/sample counts at `0x026DB3D4` / `0x026DB408`. It receives:

1. r3: array of planar signed-32-bit channel pointers.
2. r4: registered user data.
3. r5: `{u32 channels, u32 samples}`.

The new queue passes all three and runs the actual guest function. The first
live fix trace observes repeated begin/return of `0x026DB378`, followed by
nonzero captured and popped stereo output where the control was silent.
The two-argument header is insufficient for this game. No game-derived source
or trace is included here; these are address/ABI observations.

## Renderer-rate correction

The first restored-music run exposed a separate existing error: AX accepted a
renderer setting but always decoded 144 samples per 3 ms as though it were
48 kHz. The live game selects **renderer 0 / 32 kHz / 96 samples** (confirmed by
`AUDIO_INIT`). Its title, world-map and field AAC files are 48 kHz stereo and
its music voices request SRC ratio 1.5. Applying that ratio to 144 input samples
consumes 216 source samples per tick instead of the intended 144.

AXInit now selects its legacy 32 kHz rate; AXInitWithParams honors both renderer
choices. Auxiliary processing receives 96 or 144 samples accordingly. The
configured before/after final-mix upsample stage is honored, and linear conversion
provides 144 host samples at 48 kHz. Callback cadence remains one 3 ms frame.
This does not replace the SRC filter or implement every AX effect.

User feedback after this correction: intro music sounds really good, with
unwanted deep notes underneath; map and gameplay remain distorted. **Audible
quality acceptance has not passed**. Restored nonzero music alone is not a claim
of clean sound or a whole-game audio fix.

## Audio supply timing, separate measured issue

The existing renderer calls service_audio_frame once per swap, supplying a
fixed vblank-based sample count. A 12.001-second saved-game window produced
7.56 seconds of audio (0.630 audio seconds per host second), rounded at the
trace's 120-frame reporting intervals. This establishes undersupply below the
intended swap rate; it does not identify every source of distortion/deep notes.

`NWIIU_AUDIO_WALL_CLOCK=1` is an **opt-in comparison**, off in every profile. It
uses elapsed monotonic host time at the existing service points, carrying
fractional samples. It primes one video interval and caps catch-up at 100 ms
per call after pauses. It changes neither guest clock nor render pacing and
introduces no audio thread. The host capture ring holds up to 64 x 3 ms blocks
so a 50 ms render interval does not overflow the previous 16-block ring while
its callbacks are processed. Rendering can still delay service; this does not
guarantee underrun-free output or solve guest stream starvation.

The live clock comparison supplies 11.88 seconds of audio in a 12.001-second window
(rounded counts), versus the earlier 7.56 seconds. User feedback: map music is
more recognisable with minor glitches; gameplay music is now at the correct
speed with glitches. Intro music still has low notes; tuba-like/deep notes persist
on the map, with shorter intermittent low notes in gameplay. The title and map
files both report AAC LC / 48 kHz stereo, so a differing AAC profile is not an
established explanation. Supply correction does not establish the cause of those
remaining artifacts. Keep the option opt-in pending movie/long-play acceptance;
no clean-audio or full audio completion claim is made.

## Mute / Unmute

A host button at the top right of the native window toggles SDL audio stream
gain between 1 and 0, changing its action label between Mute and Unmute. It is
also shown during shader prewarm, loading and native movie presentation. Its
layout scales with the window's pixel density; mouse hit testing uses window
coordinates. It leaves decoding, callbacks and guest playback state running.

The user manually confirmed both mute and unmute work. Automated native clicking
did not establish a toggle, so the manual confirmation is the interaction evidence.
The button starts unmuted on each launch; it does not change system volume or
persist a preference. Native movie placement builds but has no movie playtest.

## Verification and local artifacts

Twenty synthetic scheduler scenarios cover Aux C-only left/right, return
mute/half/full gain, additive main+aux and saturation, TV/DRC isolation including
DRC instance 1, three callback arguments and shape, post-final guest writes,
multiple queued frames, reset/unregistration, missing final callback, 32/48 kHz
source consumption, both upsample stages, and injected 60/20 Hz, repeated/backward host timestamps, bounded long-pause
catch-up and the no-aux diagnostic. These preserve the borrowed caller's registers. Existing main PCM,
negative-sample and independent movie/app callback tests also pass.

Eight targeted CTests passed after building their targets: CafeRuntime, Machine,
three host-thread sleep/contention checks, CafeCoreinit, CafeFilesystem and
CafeProcUi. Earlier attempts against three not-yet-built targets reported
Not Run; these targets were subsequently built and passed. Initial new-test
failures were corrected before live validation; old test executables are not
credited as new-case passes. Runtime/native builds and whitespace check pass.

Local-only evidence:

- `/private/tmp/colorsplash-music-fix-20261202/`: first auxiliary-path run;
  current runtime/main, shader optimization on, Metal/color-splash-fast. Heavy
  callback tracing makes it unsuitable for performance claims. User heard
  recognisable but fast/glitchy title music and distorted map/gameplay.
- `/private/tmp/colorsplash-music-rate-button-20261202/`: corrected renderer rate
  and mute button, game selected 32 kHz; user feedback and supply window above.
- `/private/tmp/colorsplash-music-clock-20261202/`: opt-in host-clock comparison.
- Reproduction scripts use the corresponding `/private/tmp/colorsplash-music-*.py`
  files. Manifests record exact args/flags and copied-save paths. Normal launch
  must retain `NWIIU_SHADER_OPTIMIZE=1`, Metal and `color-splash-fast` to match the
  user's optimized build. Audio driver is real SDL, not dummy.

Original prepared-replay and usual apps remain unchanged. Test app binaries,
logs, raw frames, game assets and saves remain outside Git. Final live status
and clock comparison result are recorded in the current handoff.

## Overnight stop and reported FPS regression

The user reports ~13 FPS in a fountain view previously around 20. No matched
comparison has yet attributed the loss. Host audio begin/mixing/finalization
occupies ~35 of 1571 main-thread samples in a 3-second profile (~2.2%); guest
callback execution is elsewhere in generated dispatch and is not included in
that figure. This is not evidence that total audio overhead is negligible.
A new live controller compares full audio, no auxiliary callbacks/returns, and
swap-clock supply in the same scene. It builds and passes focused tests but has
not had a gameplay comparison. User requested sleep; game closed, exit 0. Read
the current handoff for the preserved app and persistent launcher.
