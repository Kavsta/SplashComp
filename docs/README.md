# Project documentation

This directory holds collaborator guides, references, current handoffs and dated
investigation records.

## Start here

- [macOS build guide](building/macos.md)
- [Release notes and verification](release.md)
- [Licensing and third-party attribution](licensing.md)
- [Current Color Splash handoff](handoffs/current.md)
- [Evaluating the 2026-12-05 fast-profile defaults](handoffs/2026-12-05-evaluate-fast-profile.md)
- [Performance prompt for a collaborator's agent](handoffs/2026-12-05-performance-agent.md)
- [Complete integration-to-publication handoff and change inventory](handoffs/2026-12-02-publication.md)
- [Profile-switch continuation checkpoint](handoffs/2026-12-01-business-profile.md)
- [2026-12-01 safety integration and verification](handoffs/2026-12-01-safety.md)
- [Active backlog](../TODO.md)
- [Environment variables and runtime switches](env.md)
- [Wind Waker HD bring-up](games/wwhd-bringup.md)
- [Bring-up step: shipped shader list and startup precompile (every title)](games/bringup-shader-list.md)

## Investigations

- [Renderer, replay retirement and world-map trials](investigations/2026-12-04-demanding-route-trials.md)

- [Fountain and plaza route CPU, Metal and GX2 attribution](investigations/2026-12-04-fountain-route-attribution.md)

- [Demanding gameplay routes, steady frame times and first-visit stalls](investigations/2026-12-04-demanding-area-baselines.md)

- [Renderer cache trials and faster index hashing](investigations/2026-12-04-renderer-cache-trials.md)

- [Renderer preparation and GX2 replay: fresh fountain costs, cache validation, hashing and primary-source research](investigations/2026-12-04-renderer-replay-research.md)

- [Remaining fountain frame budget: repeated draw work, broad guest CPU costs and concurrency limits](investigations/2026-12-04-fountain-frame-budget.md)

- [Fountain followthrough: remaining pairs, friend build audit, integrated route and fresh profile](investigations/2026-12-04-fountain-performance-followthrough.md)

- [December 3 fountain baseline from PR #25](investigations/2026-12-03-fountain-fps-baseline.md)

- [Renderer preparation: measured costs, direct texture reads and rejected sample cache](investigations/2026-12-03-render-preparation.md)

- [Link-only fountain comparison: smaller executable, no FPS gain](investigations/2026-12-03-dead-strip-fountain.md)

- [Normal fountain follow-up: geometry, CPU regions and link-only preparation](investigations/2026-12-02-normal-fountain-followup.md)

- [Larger FPS targets: draw costs, GPU presentation and asynchronous surfaces](investigations/2026-12-02-larger-fps-renderer-path.md)

- [DRC filter correctness proofs and focused zero-cycle FPS experiment](investigations/2026-12-02-audio-filter-cycles.md)

- [Original fountain audio regression: pre-audio build and live clock controls](investigations/2026-12-02-fountain-audio-regression.md)

- [Title music stream-handoff fix and PCM cross-validation](investigations/2026-12-02-title-music-stream-handoff.md)

- [Guest audio costs and checked bulk-buffer experiment](investigations/2026-12-02-audio-work-costs.md)

- [Focused fountain audio-mode FPS comparison](investigations/2026-12-02-audio-fps-comparison.md)

- [Auxiliary music implementation, renderer rate and mute button](investigations/2026-12-02-auxiliary-music-fix.md)

- [Missing title/gameplay music: auxiliary routing diagnosis](investigations/2026-12-02-missing-music.md)

- [Prepared display-list commands: first proof and unchanged FPS](investigations/2026-12-02-prepared-command-replay.md)

- [Optimized fountain CPU/GPU profile and next major target](investigations/2026-12-01-optimized-critical-path.md)

- [Retained shader optimizer: initial build and route validation](investigations/2026-12-01-retained-shader-validation.md)

- [Research map for the next major FPS changes](investigations/2026-12-01-large-optimization-roadmap.md)

- [Larger execution and fragment-shader bottlenecks](investigations/2026-12-01-major-bottlenecks.md)

- [Call-connected function-region results](investigations/2026-12-01-function-dispatch-regions.md)

- [GPU residency and native loop-region results](investigations/2026-12-01-residency-and-loop-regions.md)

- [Limited direct-dispatch prototype results](investigations/2026-12-01-direct-dispatch-prototype.md)

- [Fountain dispatch loops and draw costs](investigations/2026-12-01-fountain-loops-and-draw-costs.md)

- [Display-list fragmentation investigation](investigations/2026-11-30-fragmentation.md)

## Archive

See [the archive index](archive/README.md) for dated status snapshots, old
handoffs and superseded backlog notes. Archived documents preserve what was
known at the time; live process IDs, branch names and next-step lists may have
expired.

## Date and naming convention

Keep maintained guides and references at stable names without dates. Use
YYYY-MM-DD-topic.md for point-in-time reports and archived handoffs. The date
means when that snapshot was recorded. Replace the content of current.md as the
active handoff changes, and move the superseded version into archive with its
original date.
