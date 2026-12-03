# Title music: stream address handoff fixed

2026-12-02, source `ed6b645` plus preserved local music work. The user selected
title audio quality and reports the repaired title sounds **perfect**. Their
requested digital cross-validation is complete. Map/gameplay music and movies
have not been revalidated with this fix.

## Cause and change

The guest queues its next allocation with `AXSetVoiceLoopOffsetEx` before the
current allocation finishes. Runtime incorrectly overwrites the live decode
base with that future buffer. One pointer represents current, loop and end
addresses. `AXSetVoiceEndOffsetEx` has the same conflation; the Ex current-offset
getter also ignores its supplied reference base.

Bounded HLE events show loop setters at LR `0x026E5DE4`, initially while current
offset is 144, and end setters at LR `0x026E5DB8` after a loop. Guest source
`0x026E5D40..0x026E5DE4` checks loop count and queues stream allocations. PCM
evidence shows stale fragments at 1,024-sample AAC boundaries: of 35,903 large
left-channel errors, 35,713 match the previous block within two PCM units.
Most are within the first 128 samples of a new block. The right channel has
the same pattern.

`AxVoice` now has independent current, loop and end bases, switching the decoder
at the actual loop point. Ex/ordinary APIs translate relative offsets in PCM16
samples, PCM8 bytes or ADPCM nibbles. Reference-base updates preserve playback
addresses, and guest offset mirrors use the same conversions. No decoder math,
filter, gain, scheduler, audio-supply or rendering change was made for this fix.
Existing routing, optional host clock and mute button remain intact.

The [AX header](https://raw.libretro.com/doxygen/a07064_source.html) confirms
the Ex setters/getter accept explicit sample bases. Signatures alone do not
prove semantics; the guest sequence, regression and captured samples supply
the project-specific evidence.

## Cross-validation

Before/after captures each contain **576,000 consumed source samples per channel**
(12 seconds). Each is independently aligned to a local FFmpeg decode of
`BGM_SYS_Title_aac.aac` (48 kHz AAC stereo). These are different passages;
a common 1.062-second passage is also compared below. Runs use full rendering,
Metal, `color-splash-fast`, shader optimization, warm held prewarm, real SDL
audio and host clock. No scripted A input is sent.

| Source metric against reference | Before L / R | Fixed L / R |
| --- | ---: | ---: |
| RMS error, PCM units | 511.86 / 550.28 | **0.845 / 0.795** |
| Correlation | 0.94618 / 0.94576 | **0.999999926 / 0.999999944** |
| 99th percentile absolute error | 2,729 / 3,045 | **2 / 1** |
| Longest stale fragment, samples | 128 / 128 | **0 / 1** |
| Stale runs of eight or more samples | 591 / 578 | **0 / 0** |

The isolated one-sample right-channel match is not a repeated fragment. Small
decoder residuals remain: maximum errors 55/34 units, 192/111 samples above
eight units. FFmpeg's fixed-point AAC decoder gives essentially the same
sub-unit RMS residual. This is **not bit-identical AAC decoding**.

The shared passage spans 50,960 samples/channel, starting at reference sample
771,872. RMS drops from 602.74/543.44 to **0.799/0.806**, and errors over eight
units drop from 3,032/3,041 to **14/16** on that exact passage.

All full-capture stage checks pass:

- Consumed PCM predicts each post-SRC/gain voice output exactly.
- Music voice outputs equal pre-effect TV Aux C exactly.
- Pre/post Aux C callback buffers are identical in this title passage.
- Pre/post TV final callback buffers are identical.
- Post-final samples equal host capture exactly; no clipping (peak 11,930).
- Reconstructing summation/conversion from captured main/music planes reproduces
  every final stereo sample exactly.

Producer output contains 12.000 audio seconds over 12.0035 host seconds between
first/last captured frame starts. This is not a recording of speaker timing or
proof about every SDL gap. The user's live listening feedback corroborates
the title result. Legitimate low-frequency music content is preserved.

## Verification and reproduction

The new streaming regression fails before the fix and passes afterward for
PCM16, PCM8 and ADPCM: early queueing, boundaries within a frame, independent
endpoint/reference bases, relative queries, metadata-base updates and looping
back to a lower allocation. Final CafeRuntime/Machine tests and whitespace check
pass. Capture-enabled Machine tests also passed before the address repair.
Only runtime/canonical main were rebuilt; existing guest objects were reused.

`NWIIU_AUDIO_CAPTURE_DIR=<local directory>` opts into PCM evidence. Create
`capture.start` there to begin one capture: at most 4,000 quanta (nominally
12 seconds), 64 MiB and 128 files. Files are signed little-endian 32-bit PCM;
names specify rate/channels. `frames.tsv` includes offsets and monotonic time;
up to 4,096 address-update events include guest LR/arguments. Capture precedes
host mute/gain. Ordinary launches do no capture I/O; diagnostic FPS is not a
clean benchmark.

Working app: `build/color-splash/Color Splash Music Stream Fix.app`.
SHA-256: `842210c60e6e6bfd954359932d48d7a73cbe66cdcd69d38ab390bb41d7cfbe28`.
Usual apps and original saves are preserved. At this checkpoint title PID
**39949** was running, audible, keyboard control, mode `audio`, bounded capture
done. It subsequently stopped normally for [the fountain FPS comparison](2026-12-02-fountain-audio-regression.md); see the current handoff for the live process.
No guest fault/arena exhaustion is logged through verification. Earlier test
games stopped normally. No commit, GitHub, fetch, merge or push occurred.

Evidence is at `/private/tmp/colorsplash-title-audio-20261202/`, with a persistent
copy at `~/Library/Application Support/nWiiURecomp/playtests/title-audio-2026-12-02/`:
`cross-validation.json`, scripts, baseline/fixed captures, HLE trace, regression
and build logs, and `checkpoint.json`. The persistent `run.py` launches the
preserved app at title with capture/tracing off. Stop the current instance
before another launch. PCM, references, logs, saves, game files and builds stay
outside Git. Next recheck map/gameplay; title success does not close broader
audio quality, movie sound or FPS-related output gaps.
