# Wii U Native Porting Framework for macOS

**Project overview draft — early planning, not a release announcement**

The goal is to build a macOS toolchain that turns Wii U game executables into
native Mac applications. It should analyze a Wii U title, generate native
PowerPC code, provide the Wii U system services the title needs, and translate
GX2 graphics into a host graphics API. The long-term goal is a reusable
framework for multiple games, with clear per-game compatibility reports and
build instructions.

This framework is not finished. The current repository contains the foundation
and an active Paper Mario: Color Splash porting effort. A game that compiles or
reaches its title screen is not yet a complete native port.

## What exists today

- **RPX/RPL analysis:** an analyzer parses executables, relocations, functions,
  and control flow, and writes a machine-readable manifest.
- **PowerPC recompilation:** the recompiler emits C++ code for guest
  instructions and creates a native project from a game profile.
- **Runtime foundation:** guest memory, an Espresso interpreter, Cafe OS HLE,
  filesystem and input services, and GX2/Latte graphics support are present.
- **macOS host:** the native runner uses SDL3 and Vulkan through MoltenVK.
  H.264 decoding currently uses Apple VideoToolbox.
- **Game profiles and shader tools:** the code already has a profile system
  and tools for walking and decoding several Wii U shader containers.
- **Reference implementations:** Cemu and Decaf are used to investigate Wii U
  behavior where the local implementation needs comparison.

The code is therefore a **working toolchain foundation**, not yet a
general-purpose one-click porting product. Game profiles, HLE coverage, and
graphics behavior still need title-by-title validation.

## Current game milestone: Paper Mario: Color Splash

The current game project has reached and rendered the title screen on the
development Mac. A run also decoded H.264 frames, though visible movie playback
has not been verified. After input, the native renderer still falls back on a
missing pixel uniform-block binding in the GX2/PM4 path. Gameplay and a full
playthrough are not verified.

The active rendering evidence and next investigation are recorded in
[`RENDERING-HANDOFF.md`](RENDERING-HANDOFF.md); the broader game backlog is in
[`TODO.md`](TODO.md). This work should remain the immediate priority. The
general framework can be designed in parallel, then extracted after the game
work clarifies which runtime changes are reusable and which are title-specific.

## What makes the framework genuinely general

1. **A repeatable title onboarding path.** Given an RPX/RPL set, the tool
   should identify executables and dependencies, generate a profile, report
   unresolved imports, and explain the work required before a native boot.
2. **A compatibility contract.** Profiles should hold title identity and
   configuration only. Runtime behavior should not depend on scattered
   per-game addresses or special cases hidden in shared code.
3. **Visible HLE coverage.** The tool should list missing and stubbed imports,
   distinguish harmless startup imports from blockers, and make it easy to add
   a tested implementation with the correct guest ABI.
4. **A renderer verification path.** GX2 state, vertex formats, textures,
   shader uniforms, draw calls, and fallbacks need targeted logs and regression
   captures. Successful window creation alone must not count as a graphics
   pass.
5. **A macOS application workflow.** Generated builds need a predictable
   layout for user-provided game files, saves, configuration, controller
   mapping, logs, and packaged application output.
6. **Evidence across multiple games.** A general claim needs at least two
   separately configured titles exercising the same shared runtime, with a
   public compatibility matrix describing what was actually tested.

## Suggested roadmap

### Stage 1 — finish the current game milestone

- Resolve the Color Splash post-title GX2 uniform/resource-state failure.
- Verify the movie path visually and confirm audio behavior.
- Establish reliable input and get into gameplay.
- Record the exact build, game profile, logs, and known limitations.

### Stage 2 — extract the shared framework

- Audit shared runtime code for hard-coded title assumptions.
- Make a single, documented game-profile path from analysis through generation
  and launch.
- Add an import/HLE report to the normal developer workflow.
- Separate general runtime behavior from Color Splash compatibility fixes.

### Stage 3 — make macOS onboarding usable

- Provide one setup guide and a reproducible configure/build command.
- Add clear checks for toolchain dependencies and Vulkan/MoltenVK availability.
- Give generated projects stable paths for game data, saves, logs, and config.
- Add a controller configuration interface and a basic app packaging flow.

### Stage 4 — verify the general claim

- Use the same framework to configure and launch multiple titles.
- Publish per-title boot, rendering, audio, input, and gameplay results.
- Add CI for host-only builds and unit tests, with a documented manual graphics
  acceptance run for hardware-dependent behavior.

## Immediate work available

While the friend continues the Color Splash graphics work, the following can be
prepared without changing the active game build:

- agree on a name and scope for a separate general-framework repository;
- document the profile and import-report workflow already present in the code;
- inventory title-specific runtime changes as reusable, conditional, or
  Color-Splash-only;
- define the compatibility report the tool should produce for every title;
- decide whether SDL3/Vulkan through MoltenVK is the first supported macOS
  backend or whether direct Metal support is a separate milestone.

## Repository and publishing note

The current `Paper-Mario-Color-Splash-Recomp` repository is the game-specific
collaboration space. A separate framework repository would keep the reusable
tool's scope clear while this game is being finished. This page documents that
proposal; it does not create the separate framework repository.

Before making a new repository public, confirm the project license and
upstream attribution. The current repository's `LICENSE` file is an invalid
placeholder, so licensing needs to be resolved before advertising the code as
a distributable framework.
