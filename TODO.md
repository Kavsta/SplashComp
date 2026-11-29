# Project backlog

Updated 2026-11-30. Read the [current handoff](docs/handoffs/current.md) for
measurement details and limitations.

## Current priorities

- [ ] Run a matched baseline / GPU stage-reuse / baseline comparison at the
  fountain. The candidate is opt-in; its gameplay FPS effect is unknown.
- [ ] If staging reuse shows a repeatable gain, verify rendered output, movement
  and area transitions before considering any default change.
- [ ] Map the expensive fragment passes to shader IDs and render-target
  dependencies before changing graphics state or shaders.
- [ ] Recheck longer transition stability and arena allocation behavior.
- [ ] After the performance work, return to movie audio/video glitches and
  remaining rendering artifacts.

## Known state

The fountain baseline measured about 15.3 FPS. A 120-swap upload measurement
found roughly 6.02 MB/frame of repeated immutable vertex data within 38.04 MB of
total staging, but saved no bytes because baseline mode kept normal copies. The
GPU staging candidate has not been tested in gameplay. Stable 30 FPS, long-run
transition stability, movie audio/video and complete gameplay remain unverified.

The earlier detailed checklist is preserved in
[the dated backlog archive](docs/archive/planning/2026-11-30-backlog-history.md).
