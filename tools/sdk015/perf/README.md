# Stage 6 measuring tools (not shipped)

| File | What |
|---|---|
| `perf_run.ps1 -Label <name> [-Extra --a=b,--c=d] [-Affinity F] [-Exe <exe>] [-Start 50] [-Measure 60]` | One measured run of the bare title: loads the test save into free roam (keys of stage 1), then measures a fixed window: PresentMon frame times (the AMD driver's `PresentMon-x64.exe`), process and per-thread CPU, the `MEASURE` lines of a build with `measure-counters.patch`, and any build or other game seen during the window (`OtherWork` in `summary.json`; a run with other work is worthless). Writes `build/perf/<name>/`. Waits for an idle PC first. |
| `bench_setup.ps1 -Source <dist> -Target <test dist> [-ResScale 2]` | Benchmark: a test folder from a dist folder that never writes to it (exe, DLLs and `core` copied; in `game` the packfiles, data and videos are junctions, the rest copies) with the same settings for every build: windowed, FPS cap off, V-Sync off, resolution scale 2, autobench. Writes the marker `sr_benchmark_folder.txt`. Delete one only with `-Target <test dist> -Remove` (Windows PowerShell's `Remove-Item -Recurse` follows junctions into the install). |
| `bench_guard.ps1` | The check both scripts make before writing or deleting: a benchmark folder holds the marker; the installed game (`C:\Games\SaintsReborn` and below) is refused outright. bench_setup sets up again or removes only a marked folder (an empty or new one it may create). |
| `BenchRoute/` | Benchmark mod: idles at the save's spot, then puts the player on a street and turns the camera 12 degrees a second, timed in wall seconds, logging `BENCH` lines (and the heading every 10 s). |
| `bench_run.ps1 -Label <name> -Dist <test dist> [-Exe <exe>] [-GameArgs a,b] [-PresentMon <exe>]` | One benchmark run in a marked folder (PresentMon: `-PresentMon`, else `PresentMon*.exe` on PATH, else AMD's driver copy; none, or a capture without frames, stops the run): BenchRoute as the only mod, then two windows started on its log lines (idle 25 s, turn 55 s): PresentMon frame times (mean, p50, p95, p99, 1% low, CPU / GPU busy, seconds covered), process and per-thread CPU, RAM, video memory, screenshots. Writes `build/bench/<name>/`. Waits for an idle PC first. |
| `bench_table.ps1 -Sides "A=run1,run2;B=run3,run4"` | Markdown tables of runs and per-side means; leaves out windows with other work or a capture under 90 % of the window. |
| `measure-counters.patch` | MEASURE ONLY SDK commit (on top of `40-perf`): logs host commit calls made / skipped and packfile reads / exact repeats every 10 s. Never part of `sdk-patches`. |

Results and how they were read: `saints-reborn-research/notes/server/sdk_v015_stage6_perf.md` (stage 6) and
`sdk_v015_benchmark.md` (v0.10 against v0.15).
