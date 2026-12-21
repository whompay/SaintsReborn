# rexglue SDK v0.15 port tools

Port of Saints Reborn from rexglue v0.10.0 to v0.15.0. Plan and results:
`saints-reborn-research/notes/server/sdk_v015_migration_plan.md` and `sdk_v015_stage_log.md`.

## Scripts (Windows PowerShell 5.1)

| Script | What it does |
|---|---|
| `env.ps1` | VS 2022 dev shell (MSVC libs, Windows SDK, CMake, Ninja) + LLVM 22 first on PATH (`$env:SR_LLVM`, default `C:\Users\Joseph\dev\toolchains\llvm-22.1.8`). v0.15 refuses Clang < 22 on Windows. |
| `build_sdk.ps1 [-Rebuild] [-Tests]` | Clones v0.15.0 into `build/rexglue-sdk-v015` if missing, makes branch `saints-reborn/v0.15` from the patch series below, builds and installs into `build/rexglue-sdk-v015-install`, then removes the CMake user-registry entry the install adds. |
| `stage1.ps1 -Game <folder with default.xex> [-CodegenOnly]` | v0.15 codegen on a copy of `project/saintsrow_manifest.toml` and the bare title build (`bare/`) in `build/sdk015-bare`. |
| `build_project.ps1 -Game <folder with default.xex> [-Reconfigure] [-Target <t>]` | Stage 2: builds `project/` (the game with the port's host code) as setup does; the build runs codegen from `project/saintsrow_manifest.toml` (the script copies `default.xex` to the worktree's git-ignored `dist\game`). Build folder `build/sdk015-project/game`. Waits while another game or build runs. |
| `run_bare.ps1 -Game <game folder> -Out <test folder> ...` | Runs the built title windowed with the game folder read-only and every write (config, logs, saves, caches) in `-Out`; timed keys (`-Keys 23:Shift+Down,25:Space,28:L`), pictures (`-Shots 20,45`), extra settings (`-Extra --hid.mnk_mode=true`). `-Exe` runs another build (the project's: `build\sdk015-project\game\saintsrow.exe`); `-Prepare <dist>` copies the core parts, `player_name.txt`, `kbm_ui.bin`, the newest save and the profile settings from an installed game's `dist` into `-Out` (copies only). Waits while another game or build runs. |
| `stage5.ps1 -Game <folder with default.xex> [-Eos <EOS SDK folder>] [-CodegenOnly]` | Stage 5 test build: the bare title plus the online layer `project/src/online` (`bare_online/`), in `build/sdk015-online`. Without `-Eos` / `$env:SR_EOS` the layer builds with Epic off. |
| `shot.ps1 -ProcessId <pid> -Out <png>` | Picture of a game window without taking the foreground (PrintWindow full content, then Windows.Graphics.Capture). |

## SDK patch series

Our SDK changes are commits on `saints-reborn/v0.15`, stored as `git format-patch` output, one folder per topic,
applied in folder order. Each topic has one owner; a session only adds or changes files in its own folder.

| Folder | Topic |
|---|---|
| `sdk-patches/00-core` | invalid indirect call logs and returns 0 (stage 1) |
| `sdk-patches/10-small` | stage 3: RADV upload padding, DXBC clamp, enumerator, map packs, read cache, user profile, `REX_GPU_PGO`, dispatcher |
| `sdk-patches/20-gpu` | stage 4: native renderer bridge, scene post, presenter |
| `sdk-patches/30-online` | stage 5: online / co-op XAM layer, sockets, EOS LAN |
| `sdk-patches/40-perf` | stage 6: performance hunks that still help on v0.15 |
| `sdk-patches/50-bigmem` | stage 6: 1 GB physical memory |

To export a folder after committing in the SDK checkout:
`git -C build/rexglue-sdk-v015 format-patch -o tools/sdk015/sdk-patches/<folder> <first-commit-of-topic>^..saints-reborn/v0.15`

## Rules on this PC

- One heavy job at a time (SDK or game build, game run): before starting one, wait while any `saintsrow`, `ninja`,
  `clang`, `clang++` or `lld-link` process runs. `run_bare.ps1` does this itself.
- The installed game `C:\Games\SaintsReborn` is read only: pass `C:\Games\SaintsReborn\dist\game` as `-Game`; never
  write there. Saves for tests are copied into the test folder (`user\B13EBABEBABEBABE\545107D1\00000001\...`).
- A test game takes keyboard focus for its key presses; keep runs short.
- Nothing is pushed; commits stay on each worktree's branch.
