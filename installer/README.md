# Saints Reborn Setup

`SaintsReborn-Setup` installs and updates Saints Reborn on Windows and Linux.
It builds the game on the player's own PC from their own disc image or game
folder. Neither the program nor the release contains game code.

What it does:

1. Downloads a portable build toolchain into the install folder
   (`build/toolchain`, on the same drive as the game): LLVM/clang 22.1.8 (only
   the parts the build uses, about 1 GB), CMake, Ninja, Python (Windows; the
   SDK's build runs a script with it), and Microsoft's C++ headers and libraries through [xwin](https://github.com/Jake-Shadle/xwin).
   The player accepts Microsoft's license for those in the window. Every
   download is checked against a SHA-256 hash in `src/config.rs` and unpacked
   by Setup itself. Nothing is installed system-wide, and Visual Studio is not
   needed. On Windows, portable Git is downloaded when Git is missing. Setup
   stops early when the drive has less than 6 GB free.
2. Downloads this repository (a shallow git clone) or updates it.
3. Extracts the disc image, or copies a folder with the game files, to
   `dist/game`.
4. Builds the ReXGlue SDK (v0.15.0 with the patch series in
   `patches/rexglue-sdk`, applied with `git am` in folder order), builds
   the game (its build recompiles `default.xex` first) and copies everything
   to `dist`, the SDK's module DLLs included. Each step is skipped when its
   inputs have not changed. The profiles in `pgo/` are used only when
   `pgo/llvm_version.txt` names the clang version Setup uses.
5. Installs the online pack when it matches the source (the stamp is the
   same as `scripts/online_stamp.ps1`), and creates shortcuts. The pack
   (`SaintsRebornOnline.dll` next to the exe, the Epic co-op DLL, the Epic DLL
   and `eos.ini`) is made with `scripts/make_online_pack.ps1`, see
   [docs/BUILDING.md](../docs/BUILDING.md#online-play-and-the-online-pack).
   The files of a pack that doesn't match are removed first.

On Linux (work in progress) it builds the same Windows game with the same compiler (a cross
build) and the player runs it with Proton. The recompiler runs during the game
build, so Setup builds a Linux copy of it and hands it to the game build
(`SR_REXGLUE_TOOL`). Linux players need `git`, `python3` and the C++ standard library
headers of GCC 13 or newer (`build-essential` on Ubuntu 24.04 or newer, or
`g++-13` on 22.04; `gcc-c++`; `base-devel`).

## Command line

```
SaintsReborn-Setup --cli --dir <folder> [--iso <file> | --game-dir <folder>]
                   --accept-license [--update] [--force] [--no-shortcut]
SaintsReborn-Setup --sdk-only <source folder> --accept-license
SaintsReborn-Setup --online-stamp <source folder>
```

On Windows Setup is a window program, so a shell does not wait for it: run
the command line with `start /wait` (cmd) or `Start-Process -Wait` (PowerShell)
and read its log.

`--sdk-only` builds the toolchain, SDK and recompiler without game files.
CI uses it to test the Linux build (`.github/workflows/setup-app.yml`).

## Building

```
cd installer
cargo build --release
```

CI builds both programs, and attaches `SaintsReborn-Setup.exe` and
`SaintsReborn-Setup-linux-x64` to every published release.
