# Color Splash working line

Updated 2026-12-02. The canonical publication repository is
[Kavsta/Paper-Mario-Color-Splash-Recomp](https://github.com/Kavsta/Paper-Mario-Color-Splash-Recomp),
with `main` as its publication branch.

## Source history

The current local integration is branch `codex/color-splash-safety-2026-12-01`,
HEAD/base `eef5231f8d09b2492cd0fa22ae2b92357ae75a88`, from the friend's
`wiiu/main`. It includes 38 commits since reviewed revision `6a4d9c1` and 42
since earlier public snapshot `5db9363`, which is an ancestor. Later local
safety/performance work is included with this handoff revision. See the
[publication handoff](docs/handoffs/2026-12-02-publication.md) for its full scope.

In this checkout `origin` points to the friend repository; **`upstream` points
to Kavsta's publication repository**. Do not use a bare push. On authorized
publication, the fetched public `main` was still `5db9363`, an ancestor of this
work. No conflict merge or history rewrite was needed. Future publications must
check their destination again; never force-push over collaborators' changes.

Earlier lineage:

This working line was based on the friend repository
`computerguy526/Paper-Mario-Color-Splash-Recomp`, branch
`wiiu/pm-handoff-2026-11-28`, at base commit `ac475101`. The friend branch is
the source history, not the publication destination. The changes and follow-up
work were carried into Kavsta's repository with their history preserved.

The local handoff branch may keep the source branch's name. For current
publication state and later changes, use this repository's `main`. Do not push
to the friend repository by mistake.

## Project contents

The repository contains the shared Wii U analysis/recompilation/runtime code,
the Paper Mario: Color Splash profile and the Wind Waker HD EU v0 bring-up
profile. Game-specific status is in the [current handoff](docs/handoffs/current.md)
and [active backlog](TODO.md). The [changelog](CHANGELOG.md) records published
work.

## Build and collaboration

Use the [macOS build guide](docs/building/macos.md) for setup and game builds.
The [documentation index](docs/README.md) links runtime references and archived
reports.

Do not synchronize either remote during ordinary work. Fetch and publish only
when the user requests it; never force-push or discard local changes to resolve
a conflict. Game dumps, title keys, generated shards, caches and build output
stay outside version control.
