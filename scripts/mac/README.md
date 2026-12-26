# Saints Reborn on a Mac

Saints Reborn runs on an Apple silicon Mac through Apple's free Game Porting Toolkit (Wine with D3DMetal). The setup
builds the same Windows game as on a PC, on your own Mac from your own disc, and adds a **Saints Reborn** app that
opens the mod loader.

## What you need

- A Mac with Apple silicon (M1 or newer), macOS 14 or newer
- Your own Saints Row (Xbox 360) disc image (`.iso`)
- About 15 GB of free disk space

## Install

1. Download [this repository as a ZIP](https://github.com/whompay/SaintsReborn/archive/refs/heads/main.zip) and unpack
   it. It is only used to start: setup fetches its own copy to `~/SaintsReborn`.
2. Right-click **Install Saints Reborn** and choose **Open**. If macOS says it cannot be opened, go to
   **System Settings > Privacy & Security**, scroll down and click **Open Anyway**.
3. Choose your disc image when asked, then let it work. It installs Rosetta 2 and Homebrew if they are missing,
   downloads the build tools and builds the game. That takes about an hour, and it may ask for your Mac password once.
4. Open **Saints Reborn** in the `SaintsReborn` folder in your home folder, tick your mods and press **Play**.

### With Terminal

```bash
git clone https://github.com/whompay/SaintsReborn.git ~/SaintsReborn
~/SaintsReborn/scripts/setup-mac.sh --iso "/path/to/Saints Row.iso" --accept-license
```

`--accept-license` accepts Microsoft's license for the C++ files the build uses.
[Homebrew](https://brew.sh) must be installed first.

## Update

Double-click **Update Saints Reborn** in `~/SaintsReborn`. Only what changed is rebuilt; saves and the mod list are
kept.

## Playing

Controls, mods and co-op are as on Windows. Keys that need no fn: **Option+Enter** fullscreen / window, **`** (under
Esc) frame rate counter, **P** frame rate cap (30 / 60 / 90 / 120 / 144 / off), **V** first person view. F11, F1 and F10 do
the same as on Windows.

Saves and profiles are in `~/SaintsReborn/dist/user`. An install from before the update to ReXGlue SDK v0.15 had
them in `dist/game`; the game copies them over the first time it starts.

On a Mac the game draws at 1x resolution with FXAA and a little sharpening by default. To change that, put files next
to `saintsrow.exe` in `dist`: `aa.txt` containing `none`, `fxaa` or `fxaa_extreme`, and `look.txt` containing `off`
(or the 14 picture values mods use with `set_look`). `audio_gain.txt` sets the volume (a factor, `1.0` = the game's
mix). These files work the same on a PC, where nothing changes without them (see the options table in the
[README](../../README.md)).

Co-op by direct IP needs macOS's Local Network permission for the app; join codes work without it.
To host co-op by direct IP, macOS's firewall must also let Wine in: if **System Settings > Network > Firewall** is
on, open **Options** and set `wineserver` (in the Game Porting Toolkit's `wine/bin`) to allow incoming connections,
or other players' joins get no answer. Joining someone else's session works without it.

## What is Mac-specific

| Part | What |
|---|---|
| `scripts/setup-mac.sh` | The setup: tools (LLVM 22 from Homebrew, as on Windows), the SDK with the patch series in `patches/rexglue-sdk`, the game, the online pack, the app. The game build's codegen step runs the SDK's own Windows recompiler (`rexglue.exe`) through Wine, so a Mac generates the same code as a PC |
| `scripts/mac/` | The app's launcher, the app builder, the release ZIP, the online pack's stamp and install, a performance summary of a session's log |
| `patches/rexglue-sdk/60-mac/` | The SDK changes for the Mac: Objective-C only for a macOS target (so the Windows build configures on a Mac), a texture copy fix, and the picture passes as pixel shaders (Wine's shader compiler). Every platform applies them; the two run time changes are taken only under Wine on a Mac |
| `project/src/kbm.cpp` | Raw mouse input with the cursor pinned, under Wine only |
| `project/src/main.cpp` | DirectSound audio under Wine, the Mac keys, FXAA, the look and 1x draw resolution on Apple silicon; on every platform `aa.txt`, `look.txt` and `audio_gain.txt` when they exist |
| `project/src/hw_profile.cpp` | The GPU memory budget on Apple silicon (one pool for CPU and GPU) |

The source changes are chosen at run time (Wine on a Mac, Apple silicon), so the Windows game behaves as before as
long as none of those three files is put next to it.

The release ZIP is made with `scripts/mac/make_release.sh` (it holds only `Install Saints Reborn.command`).
