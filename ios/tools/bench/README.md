# Benchmark runs on the device

What every CPU change is judged with. The numbers come from the lines `ios/runtime/perf_ios.c` writes every 5 s
(`[fps]`, `[ft]`, `[cpu]`, `[power]`, `[sync]`) and `analyze_log.py` summarizes.

## A run

1. Install the build to measure (`bash ios/mac/install-device.sh`, USB) and the settings of the run:
   ```
   DEVICE=iPad bash ios/mac/install-device.sh --no-install --env ios/tools/bench/bench60.env
   ```
   `bench60.env` is the play settings plus `SEKIRO_BENCH=1` (every frame time in the log). A 40 fps run adds
   `--dxvk-conf ios/tools/bench/dxvk.conf.bench40` with `bench40.env`; a 60 fps run has no `dxvk.conf` (remove it).
2. Let the iPad cool down for 10 minutes, off the charger, at the same screen brightness for every run.
3. Open the game, Continue (the last save: a Sculptor's Idol chosen once and used for every run), and once the scene
   is there, touch nothing for 3 minutes. Then close the app from the app switcher.
4. `bash ios/windows/device-log.sh` pulls the log of this launch and of the 4 before it (`Sekiro-recomp.1.log` ...
   `.4.log`: the app keeps the last 5), so several runs can be made in a row and pulled together.
5. `python3 ios/tools/bench/analyze_log.py A.log B.log` compares them (the first is the reference); `--md` prints a
   Markdown table, `--from`/`--to` choose the window (seconds since the app started; by default from 20 s after
   loading to the end).

## A/B without touching the device between runs

`SEKIRO_AB=<variable>` in the environment file sets the variable to 1 at one launch and 0 at the next (a launch
count in `Documents/Sekiro-ab.txt`), and the log says which (`[bench] A/B launch N: VAR=x`; `analyze_log.py` shows
it as the "A/B side" row). `bench60-ab.env` does that with `SEKIRO_FASTWAIT` (patch 0014): copy it once, run the
game 4 times (A B A B, cooling down in between), pull the 5 logs with `device-log.sh`.

## Comparing builds

- First an A/A pair: the same build twice. Its spread is the noise floor; a change smaller than it is no result.
- Then A/B with one change per build, alternating A B A B when the effect is small.
- The figures that do not depend on the clocks iOS chooses: instructions per frame, energy (mJ) per frame and CPU ms
  per frame per thread group. FPS, 1% low and frame time percentiles are what the player sees.
- Profiling runs (`profile60.env`, `SEKIRO_SAMPLE=1`: `[sample]` lines and `Documents/Sekiro-profile.txt`) are made
  apart from benchmark runs: the sampler uses CPU itself.
