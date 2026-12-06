# framediff: deterministic-route frame dumps and pixel diff (regfix visual proof, 2026-12-06)

- `vis_route.sh <label> [env]`: fixed save copy + fixed pad script (`prisma-pad6`, keyed by swap number), exit at swap 4000,
  frame dumps every 10th swap 3420..3990 (plaza entry .. fountain), warm shared shader cache. Rig-specific paths (box b2).
- `bmpcmp.cpp` (`clang++ -O2 -std=c++17`): `pair A.bmp B.bmp [heat.ppm]` = max / mean abs diff, share of pixels over 0/2/4/24,
  8x8 cells over 24, bbox; `triple OFF1 OFF2 ON [heat.ppm]` = diff of ON vs OFF1 outside the (dilated) OFF1!=OFF2 noise mask.
- `frame_stats.sh <offA> <offB> <on>`: runs both over every common swap.
- `gate_run.sh` / `cpu_sample.sh`: gate run with a 1 s CPU sampler (game and MTLCompilerService CPU %).
Frames are game images: they stay on the box / in work/, never in the repo.
