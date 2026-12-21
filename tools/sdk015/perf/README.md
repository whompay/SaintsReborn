# Stage 6 measuring tools (not shipped)

| File | What |
|---|---|
| `perf_run.ps1 -Label <name> [-Extra --a=b,--c=d] [-Affinity F] [-Exe <exe>] [-Start 50] [-Measure 60]` | One measured run of the bare title: loads the test save into free roam (keys of stage 1), then measures a fixed window: PresentMon frame times (the AMD driver's `PresentMon-x64.exe`), process and per-thread CPU, the `MEASURE` lines of a build with `measure-counters.patch`, and any build or other game seen during the window (`OtherWork` in `summary.json`; a run with other work is worthless). Writes `build/perf/<name>/`. Waits for an idle PC first. |
| `measure-counters.patch` | MEASURE ONLY SDK commit (on top of `40-perf`): logs host commit calls made / skipped and packfile reads / exact repeats every 10 s. Never part of `sdk-patches`. |

Results and how they were read: `saints-reborn-research/notes/server/sdk_v015_stage6_perf.md`.
