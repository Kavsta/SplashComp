# Color Splash working line

Updated 2026-12-08. The release repository is
[Kavsta/Paper-Mario-Color-Splash-Recomp](https://github.com/Kavsta/Paper-Mario-Color-Splash-Recomp).
The default branch is `main`.

## Source history

The December batch merged the friend's `wiiu/main` at `31f808f`.
Kavsta's `main` received that merge, the LZMA decoder, and the final pipeline
list at `951fc63163658590c590e4264cfc891e60156dcd`. The controller and 4K
update builds on that revision. See the [release notes](docs/release.md)
for the current status.

The earlier integration started from the friend's
`wiiu/pm-handoff-2026-11-28` branch. Its history and the subsequent fixes
were carried into Kavsta's repository. See the
[December 2 handoff](docs/handoffs/2026-12-02-publication.md) for provenance.

In the integration checkout, `origin` points to computerguy526's repository
and `upstream` points to Kavsta's repository. In an ordinary clone of
Kavsta's repository, `origin` points to Kavsta. Confirm the destination
before applying a publishing instruction.

## Project contents

The repository contains the shared Wii U analysis/recompilation/runtime code,
the Paper Mario: Color Splash profile and the Wind Waker HD EU v0 bring-up
profile. Game-specific status is in the [current handoff](docs/handoffs/current.md)
and [active backlog](TODO.md). The [changelog](CHANGELOG.md) records published
work.

## Shared base and game branches

The shared line carries generic analysis/recompilation/runtime code, its tests and
the Color Splash data. Work for another title that is specific to that title
(its `configs/<title>.toml` with the `[env_profile.<name>]` rows, shader lists,
pad scripts, bring-up notes, title-only workarounds) lives on a game branch on
top of the shared line, for example `wiiu/game-tphd-*` and `wiiu/game-wwhd-*`;
generic fixes found during a bring-up go to the shared line, default off.

`tools/smoke_all.sh` is the regression smoke test for one build: ctest, then for
every title whose `configs/<title>/smoke.tsv` is in the checkout and whose dump
and runner are on the machine, a short scripted run (crash / exit swap / profile,
live-compile gate, fps and game speed, frame diff at fixed swaps against local
goldens within golden-vs-golden noise). Goldens, saves, dumps and caches stay on
the machine; see the script header for the machine file.

## Build and collaboration

Use the [macOS build guide](docs/building/macos.md) for setup and game builds.
The [documentation index](docs/README.md) links runtime references and archived
reports.

Do not synchronize either remote during ordinary work. Fetch and publish only
when the user requests it; never force-push or discard local changes to resolve
a conflict. Game dumps, title keys, generated shards, caches and build output
stay outside version control.
