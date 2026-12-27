#!/bin/bash
# Saints Reborn - setup for macOS (Apple silicon).
#
# Builds the same Windows game as setup.bat / the Setup app (a cross build with
# clang + lld + Microsoft's headers and libraries through xwin) and runs it with
# the free Game Porting Toolkit build of Wine (Direct3D 12 through D3DMetal,
# x86-64 through Rosetta 2). Nothing here contains game code: the game is built
# on your Mac from your own disc image.
#
#   scripts/setup-mac.sh --iso "/path/Saints Row.iso" --accept-license
#   scripts/setup-mac.sh --game-dir /path/with/default.xex --accept-license
#
# Each step records its completion in build/stamps; running the script again
# continues where it stopped. A log of the last run is in build/setup-mac.log.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
ISO=""
GAME_SRC=""
ACCEPT=0
JOBS=""
NO_ONLINE=0

usage() {
  sed -n '2,15p' "$0" | sed 's/^# \{0,1\}//'
  echo "Options: --iso FILE | --game-dir DIR, --accept-license, --jobs N, --no-online"
}

while [ $# -gt 0 ]; do
  case "$1" in
    --iso) ISO="${2:?--iso needs a file}"; shift 2 ;;
    --game-dir) GAME_SRC="${2:?--game-dir needs a folder}"; shift 2 ;;
    --accept-license) ACCEPT=1; shift ;;
    --jobs) JOBS="${2:?--jobs needs a number}"; shift 2 ;;
    --no-online) NO_ONLINE=1; shift ;;
    -h|--help) usage; exit 0 ;;
    *) echo "Unknown option: $1"; usage; exit 2 ;;
  esac
done

BUILD="$ROOT/build"
DIST="$ROOT/dist"
GAME_DIR="$DIST/game"
STAMPS="$BUILD/stamps"
TOOLS="$BUILD/toolchain"
SDK_SRC="$BUILD/rexglue-sdk"
SDK_INSTALL="$BUILD/sdk"
GAME_BUILD="$BUILD/game"
PREFIX="$ROOT/prefix"
GPTK_BIN="/Applications/Game Porting Toolkit.app/Contents/Resources/wine/bin"

SDK_REPO="https://github.com/rexglue/rexglue-sdk.git"
SDK_COMMIT="$(sed -n 's/^\$SdkCommit = "\([0-9a-f]*\)".*/\1/p' "$ROOT/scripts/setup.ps1")"
# Our changes to the SDK: git format-patch series, one folder per topic,
# applied in folder order on top of SDK_COMMIT (as setup.ps1 does).
SDK_PATCHES="$ROOT/patches/rexglue-sdk"
# ReXGlue v0.15 builds Windows programs only with clang 22 or newer (as setup.ps1).
LLVM_FORMULA="llvm@22"
LLD_FORMULA="lld@22"
KNOWN_XEX_SHA1="c2646093ff3926141fcf4fd630e876873d1caece"
XWIN_CRT="14.44.17.14"
XWIN_SDK="10.0.26100"
VC_REDIST_URL="https://aka.ms/vs/17/release/vc_redist.x64.exe"
ONLINE_PACK_URL="https://github.com/whompay/SaintsReborn/releases/download/online-pack/SaintsReborn-Online.zip"
MS_LICENSE_URL="https://visualstudio.microsoft.com/license-terms/"
WINE_OVERRIDES="msvcp140,msvcp140_1,msvcp140_2,msvcp140_atomic_wait,msvcp140_codecvt_ids,vcruntime140,vcruntime140_1,vcruntime140_threads,concrt140=n,b"

mkdir -p "$BUILD" "$STAMPS" "$DIST"
LOG="$BUILD/setup-mac.log"
: > "$LOG"

step() { printf '\n==> %s\n' "$1" | tee -a "$LOG"; }
note() { printf '    %s\n' "$1" | tee -a "$LOG"; }
die() { printf '\nSetup stopped: %s\n(log: %s)\n' "$1" "$LOG" | tee -a "$LOG" >&2; exit 1; }
# Runs a command with its output in the log; on failure shows the end of it.
run() {
  if ! "$@" >>"$LOG" 2>&1; then
    echo "--- last lines of the log ---" >&2
    tail -25 "$LOG" >&2
    die "a step failed: $1"
  fi
}
done_stamp() { [ -f "$STAMPS/$1" ] && [ "$(cat "$STAMPS/$1")" = "$2" ]; }
mark_stamp() { printf '%s' "$2" > "$STAMPS/$1"; }
sha1_of() { shasum -a 1 "$1" | cut -d' ' -f1; }
# Copy, then rename: a game that is still running keeps its old file.
install_file() {
  cp "$1" "$2.new" && mv "$2.new" "$2" || die "could not copy $(basename "$1") to dist."
}
# Writes stdin to a file only when that changes it, so the files the build reads
# keep their time and an update with nothing new rebuilds nothing.
write_file() {
  cat > "$1.new" || die "could not write $1."
  if cmp -s "$1.new" "$1"; then rm -f "$1.new"; else mv "$1.new" "$1"; fi
}
# One word for /bin/sh: the text in single quotes (its own single quotes escaped).
shell_quote() { printf "'%s'" "$(printf '%s' "$1" | sed "s/'/'\\\\''/g")"; }

# ---------------------------------------------------------------------------
step "Checking this Mac"
[ "$(uname -s)" = "Darwin" ] || die "this script is for macOS."
[ "$(uname -m)" = "arm64" ] || die "an Apple silicon Mac is needed (the game runs through Rosetta 2 and D3DMetal)."
if ! /usr/bin/pgrep -q oahd && [ ! -e /Library/Apple/usr/libexec/oah/libRosettaRuntime ]; then
  die "Rosetta 2 is not installed. Install it with: softwareupdate --install-rosetta"
fi
command -v brew >/dev/null || die "Homebrew is needed (https://brew.sh)."
xcode-select -p >/dev/null 2>&1 || die "the Xcode command line tools are needed: xcode-select --install"
[ -n "$SDK_COMMIT" ] || die "could not read the SDK commit from scripts/setup.ps1."
# The folder's path goes into CMake files, clang's config file and scripts as
# text, where these characters have a meaning of their own.
case "$ROOT" in
  *[\;\"\$\`\\]*) die "the path of $ROOT has one of ; \" \$ \` \\ in it. Move the SaintsReborn folder to a path without them." ;;
esac
[ -d "$SDK_PATCHES" ] || die "the SDK patches ($SDK_PATCHES) are missing. Download Saints Reborn again."
FREE_GB=$(df -g "$ROOT" | awk 'NR==2 {print $4}')
note "Free disk space: ${FREE_GB} GB"
if [ ! -f "$GAME_DIR/default.xex" ] && [ "$FREE_GB" -lt 14 ]; then
  die "about 14 GB of free disk space is needed (found ${FREE_GB} GB)."
fi
RAM_GB=$(( $(sysctl -n hw.memsize) / 1073741824 ))
if [ -z "$JOBS" ]; then
  # The recompiled sources need about 2.5 GB of RAM per compiler.
  JOBS=$(( RAM_GB / 3 )); CORES=$(sysctl -n hw.ncpu)
  [ "$JOBS" -gt "$CORES" ] && JOBS=$CORES
  [ "$JOBS" -lt 2 ] && JOBS=2
fi
note "RAM ${RAM_GB} GB, ${JOBS} parallel jobs"

# ---------------------------------------------------------------------------
step "Build tools (Homebrew: LLVM 22, lld, CMake, Ninja, xwin)"
export HOMEBREW_NO_AUTO_UPDATE=1 HOMEBREW_NO_INSTALL_CLEANUP=1
for f in "$LLVM_FORMULA" "$LLD_FORMULA" cmake ninja xwin; do
  brew list --formula "$f" >/dev/null 2>&1 || run brew install "$f"
done
LLVM_BIN="$(brew --prefix "$LLVM_FORMULA")/bin"
LLD_BIN="$(brew --prefix "$LLD_FORMULA")/bin"
[ -x "$LLVM_BIN/clang" ] && [ -x "$LLD_BIN/lld-link" ] || die "LLVM 22 / lld were not installed."
CLANG_VERSION="$("$LLVM_BIN/clang" --version | sed -n 's/.*clang version \([0-9]*\.[0-9]*\.[0-9]*\).*/\1/p' | head -1)"
[ -n "$CLANG_VERSION" ] && [ "${CLANG_VERSION%%.*}" -ge 22 ] ||
  die "clang 22 or newer was not found in $LLVM_BIN (found '$CLANG_VERSION')."
note "Compiler: clang $CLANG_VERSION"

# A different compiler: start the build folders over (old objects, CMake caches
# and the SDK built with the old compiler do not mix with the new one). This
# also clears what the setup of SDK v0.10 left: its recompiler for the Mac
# (build/sdk-host, build/host/sdk) and its generated code (build/generated).
TOOLCHAIN_KEY="clang $CLANG_VERSION"
if ! done_stamp toolchain "$TOOLCHAIN_KEY"; then
  [ -f "$STAMPS/toolchain" ] || [ -f "$STAMPS/sdk" ] && note "Preparing the build folders for the new compiler"
  rm -f "$STAMPS/sdk" "$STAMPS/game" "$STAMPS/codegen" "$STAMPS/sdk-source" "$STAMPS/host-rexglue"
  rm -rf "${GAME_BUILD:?}" "$BUILD/generated" "${SDK_SRC:?}/out" "${SDK_INSTALL:?}" "$BUILD/host/sdk" "$BUILD/sdk-host"
  mark_stamp toolchain "$TOOLCHAIN_KEY"
fi

# The PGO profiles fit only the compiler that recorded them (pgo/llvm_version.txt);
# with any other one the build goes without PGO.
GAME_PGO="$ROOT/pgo/saintsrow.profdata"
GPU_PGO="$ROOT/pgo/rexgpu.profdata"
PGO_ON=0
# (Only digits and dots are compared: a file saved on Windows may start with a byte order mark.)
[ -f "$ROOT/pgo/llvm_version.txt" ] &&
  [ "$(LC_ALL=C tr -cd '0-9.' < "$ROOT/pgo/llvm_version.txt")" = "$CLANG_VERSION" ] && PGO_ON=1
if [ "$PGO_ON" = "0" ] && { [ -f "$GAME_PGO" ] || [ -f "$GPU_PGO" ]; }; then
  note "The PGO profiles in pgo/ were recorded with another compiler; building without PGO."
fi

step "Wine (Game Porting Toolkit, free)"
if [ ! -x "$GPTK_BIN/wine64" ]; then
  brew tap | grep -qx "gcenx/wine" || run brew tap gcenx/wine
  run brew install --cask gcenx/wine/game-porting-toolkit
fi
[ -x "$GPTK_BIN/wine64" ] || die "Game Porting Toolkit was not installed."

# ---------------------------------------------------------------------------
step "Microsoft C++ headers and libraries (xwin)"
WINSYSROOT="$TOOLS/winsysroot"
if [ ! -d "$WINSYSROOT/VC" ]; then
  if [ "$ACCEPT" != "1" ]; then
    die "the Microsoft C++ headers and libraries come under Microsoft's Visual Studio license ($MS_LICENSE_URL). Run again with --accept-license to accept it."
  fi
  mkdir -p "$TOOLS"
  run xwin --accept-license --log-level warn --http-retry 3 --cache-dir "$TOOLS/xwin-cache" \
    --crt-version "$XWIN_CRT" --sdk-version "$XWIN_SDK" \
    splat --use-winsysroot-style --preserve-ms-arch-notation --output "$WINSYSROOT"
  rm -rf "${TOOLS:?}/xwin-cache"
fi

# Compiler wrappers: every call targets Windows with the xwin sysroot and lld.
# (macOS file systems ignore case by default, so the Linux case overlay of the
# Setup app is not needed.)
mkdir -p "$TOOLS/bin"
write_file "$TOOLS/win.cfg" <<EOF
-Xmicrosoft-windows-sys-root "$WINSYSROOT"
-fuse-ld=lld
-Wno-unused-command-line-argument
EOF
for t in clang clang++; do
  printf '#!/bin/sh\nexec %s --config=%s "$@"\n' "$(shell_quote "$LLVM_BIN/$t")" \
    "$(shell_quote "$TOOLS/win.cfg")" | write_file "$TOOLS/bin/$t"
  chmod +x "$TOOLS/bin/$t"
done
for t in llvm-rc llvm-ar llvm-ranlib llvm-mt llvm-lib llvm-profdata; do ln -sf "$LLVM_BIN/$t" "$TOOLS/bin/$t"; done
for t in lld lld-link ld.lld; do ln -sf "$LLD_BIN/$t" "$TOOLS/bin/$t"; done
CROSS="$TOOLS/windows-x64.cmake"
write_file "$CROSS" <<EOF
# Builds Windows x64 programs with clang + lld + the xwin headers/libraries.
set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR AMD64)
set(CMAKE_C_COMPILER "$TOOLS/bin/clang")
set(CMAKE_CXX_COMPILER "$TOOLS/bin/clang++")
set(CMAKE_C_COMPILER_TARGET x86_64-pc-windows-msvc)
set(CMAKE_CXX_COMPILER_TARGET x86_64-pc-windows-msvc)
set(CMAKE_RC_COMPILER "$TOOLS/bin/llvm-rc")
set(CMAKE_AR "$TOOLS/bin/llvm-ar")
set(CMAKE_RANLIB "$TOOLS/bin/llvm-ranlib")
set(CMAKE_MT "$TOOLS/bin/llvm-mt")
set(CMAKE_LINKER_TYPE LLD)
# Only the release C runtime is downloaded (no debug libraries).
set(CMAKE_TRY_COMPILE_CONFIGURATION Release)
EOF
export PATH="$TOOLS/bin:$PATH"
CMAKE_COMMON=(-DCMAKE_TOOLCHAIN_FILE="$CROSS" -DCMAKE_TRY_COMPILE_CONFIGURATION=Release -DCMAKE_POLICY_VERSION_MINIMUM=3.5)

# ---------------------------------------------------------------------------
step "Game files"
if [ -f "$GAME_DIR/default.xex" ]; then
  note "Game files already in dist/game - skipping."
elif [ -n "$GAME_SRC" ]; then
  [ -f "$GAME_SRC/default.xex" ] || die "no default.xex in $GAME_SRC."
  note "Copying the game files from $GAME_SRC"
  mkdir -p "$GAME_DIR"
  run rsync -a --exclude '$SystemUpdate' "$GAME_SRC/" "$GAME_DIR/"
elif [ -n "$ISO" ]; then
  [ -f "$ISO" ] || die "disc image not found: $ISO"
  mkdir -p "$BUILD/host"
  run /usr/bin/clang++ -std=c++20 -O2 -w "$ROOT/tools/xiso_extract/xiso_extract.cpp" -o "$BUILD/host/xiso_extract"
  note "Extracting the game from the disc image (about 6 GB)"
  run "$BUILD/host/xiso_extract" "$ISO" "$GAME_DIR" --skip-name '$SystemUpdate' \
    --skip-name layer1filler.bin --skip-name layer2filler.bin
else
  die "the game files are missing. Use --iso <your disc image> or --game-dir <folder with default.xex>."
fi
[ -f "$GAME_DIR/default.xex" ] || die "the game files have no default.xex - is this an Xbox 360 Saints Row disc?"
XEX_SHA1="$(sha1_of "$GAME_DIR/default.xex")"
if [ "$XEX_SHA1" != "$KNOWN_XEX_SHA1" ]; then
  note "WARNING: default.xex is not the version this port was made for; it will most likely not work."
fi

# ---------------------------------------------------------------------------
# The game build runs the SDK's recompiler (rexglue.exe, a Windows program) and
# the game itself runs in this Wine prefix, which needs Microsoft's C++ runtime.
step "Wine prefix and Microsoft's Visual C++ runtime"
export WINEPREFIX="$PREFIX" WINEDEBUG=-all
if [ ! -f "$PREFIX/system.reg" ]; then
  run "$GPTK_BIN/wine64" wineboot -u
fi
# Wine brings its own (incomplete) msvcp140*.dll, so their presence says
# nothing. vcruntime140_threads.dll only comes with Microsoft's runtime.
MS_RUNTIME_MARK="$PREFIX/drive_c/windows/system32/vcruntime140_threads.dll"
if [ ! -f "$MS_RUNTIME_MARK" ]; then
  [ "$ACCEPT" = "1" ] || die "the Visual C++ runtime comes under Microsoft's license ($MS_LICENSE_URL). Run again with --accept-license."
  mkdir -p "$BUILD/downloads"
  run curl -fsL -o "$BUILD/downloads/vc_redist.x64.exe" "$VC_REDIST_URL"
  run "$GPTK_BIN/wine64" "$BUILD/downloads/vc_redist.x64.exe" /install /quiet /norestart
  rm -f "$BUILD/downloads/vc_redist.x64.exe"
fi
# Wine's Mac driver keeps Option for typing special characters unless told
# otherwise, so the game never saw Alt and Option+Return did nothing. Set once.
# Setup never stops Wine: a game or mod loader that is open keeps running.
for v in LeftOptionIsAlt RightOptionIsAlt; do
  grep -q "\"$v\"=\"Y\"" "$PREFIX/user.reg" 2>/dev/null ||
    run "$GPTK_BIN/wine64" reg add 'HKCU\Software\Wine\Mac Driver' /v "$v" /t REG_SZ /d Y /f
done
[ -f "$MS_RUNTIME_MARK" ] || die "the Visual C++ runtime was not installed into the Wine prefix."

# ---------------------------------------------------------------------------
# The patch series as setup.ps1 and the Setup app read it: every topic folder
# (hidden ones too), every .patch file in it (any case), both in byte order.
# One "topic<tab>file" line per patch, in the order they are applied.
series_list() (
  export LC_ALL=C
  shopt -s nullglob dotglob nocaseglob
  for topic in "$SDK_PATCHES"/*/; do
    for p in "$topic"*.patch; do
      [ -f "$p" ] && printf '%s\t%s\n' "$(basename "$topic")" "$p"
    done
  done
  true
)
SERIES="$(series_list)"
SERIES_KEY=""
TOPICS=()
last=""
while IFS=$'\t' read -r topic p; do
  [ -n "$p" ] || continue
  SERIES_KEY="$SERIES_KEY$topic/$(basename "$p") $(sha1_of "$p")"$'\n'
  if [ "$topic" != "$last" ]; then TOPICS+=("$topic"); last="$topic"; fi
done <<< "$SERIES"
SDK_KEY="$SDK_COMMIT $(printf '%s' "$SERIES_KEY" | shasum -a 1 | cut -d' ' -f1) $TOOLCHAIN_KEY"
[ "$PGO_ON" = "1" ] && [ -f "$GPU_PGO" ] && SDK_KEY="$SDK_KEY $(sha1_of "$GPU_PGO")"

step "ReXGlue SDK $(printf '%.7s' "$SDK_COMMIT") with the Saints Row patches (about 5-20 minutes)"
if ! done_stamp sdk "$SDK_KEY"; then
  # A clone made for another SDK version is made again: checkout leaves the
  # submodule folders the old version had, and the SDK's configure stops on
  # any thirdparty folder it does not know.
  if [ -d "$SDK_SRC/.git" ]; then
    rm -f "$SDK_SRC/.git/index.lock"
    stale=0
    if known="$(git -C "$SDK_SRC" ls-tree --name-only "$SDK_COMMIT" -- thirdparty/ 2>/dev/null)"; then
      for d in "$SDK_SRC"/thirdparty/*/ "$SDK_SRC"/thirdparty/.*/; do
        [ -d "$d" ] || continue
        n="$(basename "$d")"
        [ "$n" = "." ] || [ "$n" = ".." ] && continue
        printf '%s\n' "$known" | grep -qxF "thirdparty/$n" || stale=1
      done
    else
      stale=1
    fi
    if [ "$stale" = "1" ]; then
      note "Removing the ReXGlue SDK download of another SDK version"
      rm -rf "${SDK_SRC:?}" "$BUILD/sdk-host"
    fi
  fi
  if [ ! -d "$SDK_SRC/.git" ]; then
    note "Downloading the ReXGlue SDK"
    rm -rf "${SDK_SRC:?}"
    # autocrlf off so the patch series (LF) applies cleanly. A second try when
    # the connection drops during the long download.
    if ! git clone -c core.autocrlf=false "$SDK_REPO" "$SDK_SRC" >>"$LOG" 2>&1; then
      rm -rf "${SDK_SRC:?}"
      note "The download stopped; trying once more."
      run git clone -c core.autocrlf=false "$SDK_REPO" "$SDK_SRC"
    fi
  fi
  # A patch series an earlier run stopped in the middle of.
  if [ -d "$SDK_SRC/.git/rebase-apply" ]; then
    git -C "$SDK_SRC" am --abort >/dev/null 2>&1 || git -C "$SDK_SRC" am --quit >/dev/null 2>&1 || true
    rm -rf "$SDK_SRC/.git/rebase-apply"
  fi
  checkout=(git -C "$SDK_SRC" -c advice.detachedHead=false checkout --force -B saints-reborn/sdk "$SDK_COMMIT")
  if ! "${checkout[@]}" >>"$LOG" 2>&1; then
    run git -C "$SDK_SRC" fetch --tags origin
    run "${checkout[@]}"
  fi
  # Files an older version of the patches added (checkout --force leaves them).
  git -C "$SDK_SRC" clean -fdq -- include src resources cmake tools tests docs >>"$LOG" 2>&1 || true
  # Shallow submodules save several GB; full history if a server refuses.
  if ! git -C "$SDK_SRC" submodule update --init --recursive --force --depth 1 >>"$LOG" 2>&1; then
    run git -C "$SDK_SRC" submodule update --init --recursive --force
  fi
  # One commit per patch, made by setup with the patch's own date, so the SDK
  # commit is the same on every Mac and PC: no signing, no hooks, setup's own
  # committer whatever the Mac's git settings are.
  mkdir -p "$BUILD/git-no-hooks"
  for topic in ${TOPICS[@]+"${TOPICS[@]}"}; do
    patches=()
    while IFS=$'\t' read -r t p; do
      if [ "$t" = "$topic" ]; then patches+=("$p"); fi
    done <<< "$SERIES"
    [ ${#patches[@]} -gt 0 ] || continue
    note "Applying the Saints Row SDK patches: $topic (${#patches[@]})"
    if ! env -u GIT_COMMITTER_DATE GIT_COMMITTER_NAME="Saints Reborn setup" \
        GIT_COMMITTER_EMAIL="setup@saintsreborn.invalid" \
        git -C "$SDK_SRC" -c commit.gpgSign=false -c "core.hooksPath=$BUILD/git-no-hooks" \
        -c "user.name=Saints Reborn setup" -c "user.email=setup@saintsreborn.invalid" \
        am --keep-cr --whitespace=nowarn --committer-date-is-author-date "${patches[@]}" >>"$LOG" 2>&1; then
      git -C "$SDK_SRC" am --abort >/dev/null 2>&1 || git -C "$SDK_SRC" am --quit >/dev/null 2>&1 || true
      rm -rf "$SDK_SRC/.git/rebase-apply"
      die "the SDK patches in $topic do not apply. Delete the build folder and run setup again."
    fi
  done

  note "Building (a while)"
  SDK_BDIR="$SDK_SRC/out/build/saintsreborn"
  PGO_ARGS=()
  [ "$PGO_ON" = "1" ] && [ -f "$GPU_PGO" ] && PGO_ARGS=(-DREX_GPU_PGO=use -DREX_GPU_PGO_PROFILE="$GPU_PGO")
  run cmake -S "$SDK_SRC" -B "$SDK_BDIR" -G "Ninja Multi-Config" "${CMAKE_COMMON[@]}" \
    -DCMAKE_C_FLAGS=-march=x86-64-v2 -DCMAKE_CXX_FLAGS=-march=x86-64-v2 -DCMAKE_CXX_STANDARD=23 \
    "-DCMAKE_CONFIGURATION_TYPES=Debug;Release;RelWithDebInfo" -DCMAKE_DEFAULT_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="$SDK_INSTALL" -DREX_PHYSICAL_OFFSET_IN_CODE=ON ${PGO_ARGS[@]+"${PGO_ARGS[@]}"}
  run cmake --build "$SDK_BDIR" --target install --config Release -j "$JOBS"
  mark_stamp sdk "$SDK_KEY"
else
  note "Already built - skipping."
fi
[ -f "$SDK_INSTALL/bin/rexglue.exe" ] || die "the SDK was built but its recompiler (rexglue.exe) is missing."

# The recompiler the game build runs (codegen): the SDK's own Windows
# rexglue.exe through Wine, so the Mac generates exactly the code a PC does.
# It reads an argument that starts with / as an option, so the Mac paths CMake
# passes go to it as Z:/... (Wine's drive for /). It names the files it read
# the same way in the dependency file; ninja needs the Mac's paths there.
REXGLUE="$TOOLS/bin/rexglue"
write_file "$REXGLUE" <<EOF
#!/bin/sh
export WINEPREFIX=$(shell_quote "$PREFIX") WINEDEBUG=-all WINEDLLOVERRIDES=$(shell_quote "$WINE_OVERRIDES")
depfile=""
prev=""
for a in "\$@"; do
  shift
  [ "\$prev" = "--depfile" ] && depfile="\$a"
  prev="\$a"
  case "\$a" in
    /*) set -- "\$@" "Z:\$a" ;;
    *) set -- "\$@" "\$a" ;;
  esac
done
$(shell_quote "$GPTK_BIN/wine64") $(shell_quote "$SDK_INSTALL/bin/rexglue.exe") "\$@" || exit \$?
if [ -n "\$depfile" ] && [ -f "\$depfile" ]; then
  sed -i '' -e 's#[Zz]:/#/#g' "\$depfile"
fi
EOF
chmod +x "$REXGLUE"

# ---------------------------------------------------------------------------
# A new SDK: start the game build over, so the code is generated again by the
# new recompiler and nothing built against the old SDK is kept. (Marked at
# once: a build that stops half way goes on from there next time.)
if ! done_stamp game "$SDK_KEY"; then
  rm -rf "${GAME_BUILD:?}"
  mark_stamp game "$SDK_KEY"
fi
step "Building Saints Reborn (recompiles default.xex, then compiles ~34,000 functions; 10-60 minutes)"
# The x86-64-v2 build: Rosetta 2 runs it everywhere, and under the Game Porting
# Toolkit the AVX2 (v3) build measured no faster.
PGO_ARGS=()
[ "$PGO_ON" = "1" ] && [ -f "$GAME_PGO" ] && PGO_ARGS=(-DSR_PGO=use -DSR_PGO_PROFILE="$GAME_PGO")
export REXSDK="$SDK_INSTALL"
# Older Saints Reborn named a v2 build saintsrow_compat.exe; newer ones name
# it saintsrow.exe (SR_COMPAT_EXE off). The old name is not used any more.
rm -f "$GAME_BUILD/saintsrow_compat.exe"
run cmake -S "$ROOT/project" -B "$GAME_BUILD" -G Ninja -DCMAKE_BUILD_TYPE=Release "${CMAKE_COMMON[@]}" \
  -Drexglue_DIR="$SDK_INSTALL/lib/cmake/rexglue" -DCMAKE_FIND_PACKAGE_NO_PACKAGE_REGISTRY=ON \
  -DSR_REXGLUE_TOOL="$REXGLUE" -DSR_CPU_LEVEL=v2 -DSR_COMPAT_EXE=OFF ${PGO_ARGS[@]+"${PGO_ARGS[@]}"}
run cmake --build "$GAME_BUILD" -j "$JOBS"
[ -f "$GAME_BUILD/saintsrow.exe" ] || die "the build finished but saintsrow.exe is missing."

# ---------------------------------------------------------------------------
step "Copying the game to dist"
# The online pack's files fit the build they came with, which changes now:
# gone until the online step below installs the pack for this build (the
# build's own co-op DLL is Epic-less; a pack that doesn't match, or no pack,
# leaves online play off rather than half on).
rm -f "$DIST/online_pack.txt" "$DIST/online_pack_wanted.txt"
rm -rf "$DIST/core/WhompaysCoop/eos" "$DIST/core/WhompaysCoop/eos.ini" "$DIST/SaintsRebornOnline.dll"
# The mod loader first: it is the program most often still open.
install_file "$GAME_BUILD/WhompaysModLoader.exe" "$DIST/WhompaysModLoader.exe"
install_file "$GAME_BUILD/saintsrow.exe" "$DIST/saintsrow.exe"
rm -f "$DIST/saintsrow_compat.exe"
# Lets the built-in profiler name functions.
[ -f "$GAME_BUILD/saintsrow.map" ] && cp "$GAME_BUILD/saintsrow.map" "$DIST/saintsrow.map"
# The SDK's modules (rexkernel.dll, rexgpu-xenos-d3d12.dll, SDL3.dll, ...).
# rexruntime.dll and rexgpu-xenos.dll were the runtime of SDK v0.10.
rm -f "$DIST/rexruntime.dll" "$DIST/rexgpu-xenos.dll"
for d in "$SDK_INSTALL"/bin/*.dll; do install_file "$d" "$DIST/$(basename "$d")"; done
mkdir -p "$DIST/mods" "$DIST/core"
for parent in "$ROOT/modding/examples" "$ROOT/modding/mods"; do
  run rsync -a --exclude '*.c' --exclude '*.cpp' --exclude '*.ps1' "$parent/" "$DIST/mods/"
done
mkdir -p "$DIST/mods/ExampleNative" "$DIST/mods/WhompaysTrainer"
cp "$GAME_BUILD/ExampleNative.dll" "$DIST/mods/ExampleNative/"
cp "$GAME_BUILD/WhompaysTrainer.dll" "$DIST/mods/WhompaysTrainer/"
run rsync -a --exclude '*.png' --exclude '*.py' --exclude '*.c' --exclude '*.cpp' --exclude '*.h' \
  --exclude '*.ps1' --exclude '*.bak*' --exclude 'join_ip.txt' "$ROOT/core/" "$DIST/core/"
cp "$GAME_BUILD/WhompaysCoop.dll" "$DIST/core/WhompaysCoop/"
if [ ! -f "$DIST/core/WhompaysCoop/join_ip.txt" ]; then
  # Co-op was a mod before it was built in: keep an older install's join code / IP.
  if [ -f "$DIST/mods/WhompaysCoop/join_ip.txt" ]; then
    cp "$DIST/mods/WhompaysCoop/join_ip.txt" "$DIST/core/WhompaysCoop/"
  else
    cp "$ROOT/core/WhompaysCoop/join_ip.txt" "$DIST/core/WhompaysCoop/"
  fi
fi

step "Keyboard/mouse button pictures"
ZLIB="$GAME_BUILD/_deps/zlib-src"
GG="$BUILD/host/glyphgen.obj.d"
mkdir -p "$GG"
if ( cd "$GG" && /usr/bin/clang -O2 -w -c -I"$ZLIB" "$ZLIB"/{adler32,compress,crc32,deflate,inffast,inflate,inftrees,trees,uncompr,zutil}.c ) >>"$LOG" 2>&1 &&
   /usr/bin/clang++ -std=c++20 -O2 -w -I"$ROOT/project/src/wml" -I"$ZLIB" "$ROOT/tools/glyphgen/glyphgen.cpp" \
     "$ROOT/project/src/wml/packfile.cpp" "$GG"/*.o -o "$BUILD/host/glyphgen" >>"$LOG" 2>&1 &&
   "$BUILD/host/glyphgen" "$GAME_DIR/packfiles" "$ROOT/tools/glyphgen/art.txt" "$DIST/kbm_ui.bin" >>"$LOG" 2>&1; then
  note "Made dist/kbm_ui.bin"
else
  note "WARNING: the button pictures could not be made; the game will show controller buttons."
fi

step "Clothes fix"
if /usr/bin/clang++ -std=c++20 -O2 -w -I"$ROOT/project/src/wml" -I"$ZLIB" "$ROOT/tools/clothesfix/clothesfix.cpp" \
     "$ROOT/project/src/wml/packfile.cpp" "$GG"/*.o -o "$BUILD/host/clothesfix" >>"$LOG" 2>&1 &&
   "$BUILD/host/clothesfix" "$GAME_DIR/packfiles" "$DIST/core/ClothesFix/clothes.bin" >>"$LOG" 2>&1; then
  note "Made dist/core/ClothesFix/clothes.bin"
else
  note "WARNING: the clothes fix could not be made; clothes stay as in the original game."
fi

# ---------------------------------------------------------------------------
# Online play over Epic: a ready-made online pack from the GitHub release
# "online-pack", installed only when it was built from exactly this source
# (the same stamp as scripts/online_stamp.ps1).
step "Online play (Epic)"
if [ "$NO_ONLINE" = "1" ]; then
  note "Skipped (--no-online). System Link on a LAN and co-op by IP still work."
elif ! command -v python3 >/dev/null; then
  note "python3 not found - online pack skipped."
else
  mkdir -p "$BUILD/downloads"
  ZIP="$BUILD/downloads/SaintsReborn-Online.zip"
  rm -f "$ZIP"
  if WANTED="$(python3 "$ROOT/scripts/mac/online_stamp.py" "$ROOT" "$SDK_COMMIT" 2>>"$LOG")" && [ -n "$WANTED" ] &&
     curl -fsL --retry 3 -o "$ZIP" "$ONLINE_PACK_URL" &&
     python3 "$ROOT/scripts/mac/online_install.py" "$ZIP" "$DIST" "$WANTED" >>"$LOG" 2>&1
  then
    note "On (online pack installed)."
  else
    note "The online pack does not match this source (or could not be checked or downloaded): online play stays off."
    note "System Link on a LAN and co-op by IP still work."
  fi
  rm -f "$ZIP"
fi

# ---------------------------------------------------------------------------
step "Mac defaults"
# The game's own 30 fps limiter runs about 8% slow under Wine (frames of 36 ms,
# sound slowed down with it); the 60 FPS mod hands frame pacing to the port's
# limiter, which is exact. Kept as it is when a mod list already exists.
if [ ! -f "$DIST/mods/modlist.ini" ]; then
  {
    echo "; Whompay's Mod Loader - load order and on/off state."
    echo "+ SixtyFPS"
    for d in "$DIST"/mods/*/; do
      n="$(basename "$d")"
      [ "$n" = "SixtyFPS" ] || echo "- $n"
    done
  } > "$DIST/mods/modlist.ini"
  note "60 FPS mod switched on."
fi

# ---------------------------------------------------------------------------
step "Saints Reborn.app"
run /bin/bash "$ROOT/scripts/mac/make_app.sh" "$ROOT"

printf '\nDone. Open "%s/Saints Reborn.app" to pick mods and play.\n' "$ROOT" | tee -a "$LOG"
printf 'Saves and profile data are in %s\n' "$DIST/user" | tee -a "$LOG"
