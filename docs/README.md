# Project documentation

This directory holds collaborator guides, references, current handoffs and dated
investigation records.

## Start here

- [macOS build guide](building/macos.md)
- [Current Color Splash handoff](handoffs/current.md)
- [Complete integration-to-publication handoff and change inventory](handoffs/2026-12-02-publication.md)
- [Profile-switch continuation checkpoint](handoffs/2026-12-01-business-profile.md)
- [2026-12-01 safety integration and verification](handoffs/2026-12-01-safety.md)
- [Active backlog](../TODO.md)
- [Environment variables and runtime switches](env.md)
- [Wind Waker HD bring-up](games/wwhd-bringup.md)

## Investigations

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
