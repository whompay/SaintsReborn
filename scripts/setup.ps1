# Saints Reborn - build script.
#
# Builds a native Windows version of Saints Row (Xbox 360, 2006) from YOUR OWN
# copy of the game. Nothing from the game is included in this repository; the
# script extracts your disc image, recompiles the game's executable locally and
# places the result in .\dist.
#
# Usage (normally via setup.bat):
#   powershell -ExecutionPolicy Bypass -File scripts\setup.ps1 [-Iso <path>] [-Clean]

param(
    [string]$Iso = "",
    [switch]$Clean,
    [switch]$NoPause,
    # Optional: Epic Online Services folder (SDK\ + eos.ini) for online play
    # through Epic. Not part of the repository; without it online play uses
    # System Link on a real LAN / VPN and co-op joins by IP.
    [string]$Eos = $env:SR_EOS,
    # Optional: an LLVM 22 folder that is already on this PC (with bin\clang++.exe).
    # Without it setup downloads LLVM once into build\toolchain.
    [string]$Llvm = $env:SR_LLVM
)

# Native tools report failure through exit codes, checked by Run below.
$ErrorActionPreference = "Continue"
$Root = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
$Build = Join-Path $Root "build"
$Dist = Join-Path $Root "dist"
$GameDir = Join-Path $Dist "game"
$SdkSrc = Join-Path $Build "rexglue-sdk"
$SdkInstall = Join-Path $Build "sdk"
$GameBuild = Join-Path $Build "game"

$EosOn = $Eos -and (Test-Path (Join-Path $Eos "SDK\Include\eos_sdk.h"))
if ($EosOn) { $Eos = (Resolve-Path $Eos).Path }

$SdkRepo = "https://github.com/rexglue/rexglue-sdk.git"
$SdkCommit = "0a5135fadf3befbf7782a7417cef68c730c5b443"   # ReXGlue SDK v0.15.0
# Our changes to the SDK: git format-patch series, one folder per topic,
# applied in folder order on top of $SdkCommit.
$SdkPatches = Join-Path $Root "patches\rexglue-sdk"

# ReXGlue v0.15 needs clang 22 or newer on Windows; Visual Studio 2022 ships
# clang 19, so setup uses the official LLVM release.
$LlvmVersion = "22.1.8"
$LlvmUrl = "https://github.com/llvm/llvm-project/releases/download/llvmorg-$LlvmVersion/clang+llvm-$LlvmVersion-x86_64-pc-windows-msvc.tar.xz"
$LlvmSha256 = "d96c2cc1736f4eb7fa43cb9bbdf56d93551a9ae0a9aadb9c99c3c3b2b712a234"

New-Item -ItemType Directory -Force -Path $Build, $Dist | Out-Null
Start-Transcript -Path (Join-Path $Build "setup.log") -Force | Out-Null

function Step($text) { Write-Host "`n== $text ==" -ForegroundColor Cyan }
function Fail($text) {
    Write-Host "`nERROR: $text" -ForegroundColor Red
    Write-Host "A full log is in build\setup.log"
    Stop-Transcript | Out-Null
    if (-not $NoPause) { Read-Host "Press Enter to close" | Out-Null }
    exit 1
}
function Run($exe, [string[]]$argList) {
    & $exe @argList
    if ($LASTEXITCODE -ne 0) { Fail "'$exe $($argList -join ' ')' failed (exit code $LASTEXITCODE)." }
}

if ($Clean) {
    Step "Removing the game build (the SDK and the compiler stay)"
    Remove-Item -Recurse -Force -ErrorAction SilentlyContinue $GameBuild, (Join-Path $Root "project\generated"),
        (Join-Path $Build "generated"), (Join-Path $Build "stamps\game"), (Join-Path $Build "stamps\codegen")
}
$Stamps = Join-Path $Build "stamps"
New-Item -ItemType Directory -Force -Path $Stamps | Out-Null
# A step is redone when its inputs change (e.g. after pulling an update).
function Done($name, $key) {
    $f = Join-Path $Stamps $name
    (Test-Path $f) -and ((Get-Content -Raw $f).Trim() -eq $key)
}
function MarkDone($name, $key) { Set-Content -Path (Join-Path $Stamps $name) -Value $key }
function FileHash($path) { (Get-FileHash -Algorithm SHA1 $path).Hash }
function TextHash($text) {
    $sha = [Security.Cryptography.SHA1]::Create()
    ($sha.ComputeHash([Text.Encoding]::UTF8.GetBytes($text)) | ForEach-Object { $_.ToString("X2") }) -join ""
}
# CMake reads paths with forward slashes.
function CMakePath($path) { $path.Replace("\", "/") }
# Name order by character code (the order the Setup app uses), not the culture's.
function SortByName($items) {
    $byName = New-Object 'System.Collections.Generic.Dictionary[string,object]' ([StringComparer]::Ordinal)
    foreach ($item in @($items)) { $byName[$item.Name] = $item }
    $names = [string[]]@($byName.Keys)
    [Array]::Sort($names, [StringComparer]::Ordinal)
    foreach ($name in $names) { $byName[$name] }
}
# Deletes a folder; true when it is gone. (rd copes with the deep trees that
# Remove-Item in Windows PowerShell sometimes gives up on.)
function RemoveFolder($path) {
    if (Test-Path $path) { Remove-Item -Recurse -Force -ErrorAction SilentlyContinue $path }
    if (Test-Path $path) { cmd /c "rd /s /q `"$path`"" 2>$null }
    -not (Test-Path $path)
}

# Parallel compile jobs: one per logical CPU, but at most one per ~2 GB of RAM.
# The recompiled game files are huge; on an 8 GB laptop one job per thread
# runs out of memory (the build then crawls or clang crashes).
$LogicalCpus = [Environment]::ProcessorCount
$RamGB = [math]::Floor((Get-CimInstance Win32_ComputerSystem).TotalPhysicalMemory / 1GB)
$BuildJobs = [math]::Max(1, [math]::Min($LogicalCpus, [math]::Floor($RamGB / 2)))
Write-Host "Build: $BuildJobs parallel jobs ($LogicalCpus CPU threads, $RamGB GB RAM)"

# Profile-guided optimization profiles recorded from real play (pgo\): the
# build uses them when present (a clearly faster game, same behaviour).
$PgoDir = Join-Path $Root "pgo"
$GamePgo = Join-Path $PgoDir "saintsrow.profdata"
$GpuPgo = Join-Path $PgoDir "rexgpu.profdata"

# ---------------------------------------------------------------------------
# 1. Toolchain: LLVM/clang 22, Visual Studio 2022 (C++ libraries, Windows SDK,
#    CMake and Ninja) + Git
# ---------------------------------------------------------------------------
Step "Checking build tools"
if (-not (Get-Command git -ErrorAction SilentlyContinue)) {
    Fail "Git was not found. Install Git for Windows (https://git-scm.com/download/win) and run setup again."
}
# Git refuses folders it cannot prove belong to this Windows user ("detected
# dubious ownership": exFAT / FAT32 / network drives, folders made by another
# account). Setup only runs git in its own folders, so trust them all here.
$env:GIT_CONFIG_COUNT = "1"
$env:GIT_CONFIG_KEY_0 = "safe.directory"
$env:GIT_CONFIG_VALUE_0 = "*"
$vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
if (-not (Test-Path $vswhere)) {
    Fail "Visual Studio 2022 was not found. See README.md (Requirements) for what to install."
}
$vs = & $vswhere -latest -products * -version "[17.0,)" `
    -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) {
    Fail ("Visual Studio 2022 is installed but is missing components. In the Visual Studio Installer, " +
          "select 'Desktop development with C++'.")
}
# Load the x64 developer environment (C++ libraries, Windows SDK, CMake, Ninja).
$vcvars = Join-Path $vs "VC\Auxiliary\Build\vcvars64.bat"
cmd /c "`"$vcvars`" >nul 2>&1 && set" | ForEach-Object {
    if ($_ -match '^([^=]+)=(.*)$') { Set-Item -Path "env:$($matches[1])" -Value $matches[2] }
}
foreach ($tool in "cmake", "ninja") {
    if (-not (Get-Command $tool -ErrorAction SilentlyContinue)) {
        Fail "'$tool' was not found even after loading the Visual Studio environment. See README.md."
    }
}
Write-Host "Visual Studio: $vs"

# LLVM: the files the build uses from the official release (about 1 GB of
# the 3.9 GB), unpacked once into build\toolchain.
if (-not $Llvm) {
    $Llvm = Join-Path $Build "toolchain\llvm-$LlvmVersion"
    $marker = Join-Path $Llvm ".saintsreborn-complete"
    if (-not ((Test-Path $marker) -and ((Get-Content -Raw $marker).Trim() -eq "$LlvmSha256 trim1"))) {
        $downloads = Join-Path $Build "toolchain\downloads"
        New-Item -ItemType Directory -Force -Path $downloads | Out-Null
        $tarball = Join-Path $downloads ($LlvmUrl -split "/")[-1]
        if (-not ((Test-Path $tarball) -and ((Get-FileHash -Algorithm SHA256 $tarball).Hash -eq $LlvmSha256))) {
            Step "Downloading LLVM (clang) $LlvmVersion (822 MB)"
            Remove-Item -Force -ErrorAction SilentlyContinue $tarball
            & curl.exe -fL --retry 3 --progress-bar -o "$tarball.part" $LlvmUrl
            if ($LASTEXITCODE -ne 0) {
                [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
                $ProgressPreference = "SilentlyContinue"
                try { Invoke-WebRequest -UseBasicParsing -Uri $LlvmUrl -OutFile "$tarball.part" } catch { }
            }
            if (-not (Test-Path "$tarball.part")) { Fail "LLVM could not be downloaded. Check your internet connection and run setup again." }
            $sha = (Get-FileHash -Algorithm SHA256 "$tarball.part").Hash
            if ($sha -ne $LlvmSha256) {
                Remove-Item -Force "$tarball.part"
                Fail "The LLVM download is damaged (SHA-256 $sha). Run setup again."
            }
            Move-Item -Force "$tarball.part" $tarball
        }
        Step "Unpacking LLVM $LlvmVersion"
        Remove-Item -Recurse -Force -ErrorAction SilentlyContinue $Llvm
        New-Item -ItemType Directory -Force -Path $Llvm | Out-Null
        $keep = @("clang", "clang++", "clang-cl", "clang-cpp", "clang-scan-deps", "lld", "lld-link", "ld.lld",
            "llvm-rc", "llvm-ar", "llvm-lib", "llvm-ranlib", "llvm-mt", "llvm-profdata", "llvm-nm",
            "llvm-objcopy", "llvm-strip", "llvm-dlltool", "llvm-readobj", "llvm-readelf", "llvm-objdump",
            "llvm-cvtres", "llvm-symbolizer") | ForEach-Object { "*/bin/$_.exe" }
        $keep += @("*/bin/*.dll", "*/lib/clang/*")
        $tar = Join-Path $env:SystemRoot "System32\tar.exe"
        if ((& $tar --version) -match "liblzma") {
            & $tar -xf $tarball -C $Llvm --strip-components 1 @keep
        } else {
            # Older Windows 10 tar has no xz support: unpack with Git's xz.
            $gitDir = Split-Path -Parent (Split-Path -Parent (Get-Command git).Source)
            $xz = @("mingw64\bin\xz.exe", "usr\bin\xz.exe") | ForEach-Object { Join-Path $gitDir $_ } |
                Where-Object { Test-Path $_ } | Select-Object -First 1
            if (-not $xz) { Fail "LLVM could not be unpacked: this Windows has no tar with xz support and Git has no xz.exe." }
            $patterns = ($keep | ForEach-Object { "`"$_`"" }) -join " "
            cmd /c "`"$xz`" -dc `"$tarball`" | `"$tar`" -xf - -C `"$Llvm`" --strip-components 1 $patterns"
        }
        if ($LASTEXITCODE -ne 0 -or -not (Test-Path (Join-Path $Llvm "bin\clang++.exe"))) { Fail "LLVM could not be unpacked." }
        # Tools the build does not use.
        Remove-Item -Force -ErrorAction SilentlyContinue (Join-Path $Llvm "bin\liblldb.dll"), (Join-Path $Llvm "bin\libclang.dll"), (Join-Path $Llvm "bin\lldb.dll")
        Set-Content -Path $marker -Value "$LlvmSha256 trim1"
        Remove-Item -Force -ErrorAction SilentlyContinue $tarball
    }
}
if (-not (Test-Path (Join-Path $Llvm "bin\clang++.exe"))) { Fail "clang++.exe was not found in $Llvm\bin." }
$Llvm = (Resolve-Path $Llvm).Path
$Clang = Join-Path $Llvm "bin\clang.exe"
$ClangXX = Join-Path $Llvm "bin\clang++.exe"
$clangVersion = ""
$line = (& $ClangXX --version) | Select-Object -First 1
if ($line -match 'clang version (\d+)\.(\d+)\.(\d+)') { $clangVersion = "$($matches[1]).$($matches[2]).$($matches[3])" }
if (-not $clangVersion -or [int]($clangVersion -split "\.")[0] -lt 22) {
    Fail "clang 22 or newer was not found in $Llvm (found '$clangVersion'). ReXGlue v0.15 needs clang 22 on Windows."
}
# LLVM first on PATH, so every clang the SDK or the game build runs is this one.
$env:PATH = (Join-Path $Llvm "bin") + ";" + $env:PATH
Write-Host "Compiler: clang $clangVersion ($Llvm)"

# A different compiler: start the build folders over (old objects, CMake
# caches and the SDK built with the old compiler do not mix with the new one).
$toolchainKey = "clang $clangVersion"
if (-not (Done "toolchain" $toolchainKey)) {
    if (Test-Path (Join-Path $Stamps "toolchain")) { Step "Preparing the build folders for the new compiler" }
    Remove-Item -Force -ErrorAction SilentlyContinue (Join-Path $Stamps "sdk"), (Join-Path $Stamps "codegen"), (Join-Path $Stamps "game")
    foreach ($old in $GameBuild, (Join-Path $Build "generated"), (Join-Path $SdkSrc "out"), $SdkInstall) {
        if (-not (RemoveFolder $old)) { Fail "Could not delete $old. Close programs that use it and run setup again." }
    }
    MarkDone "toolchain" $toolchainKey
}

# The PGO profiles fit only the compiler that recorded them (pgo\llvm_version.txt);
# with any other one the build goes without PGO.
$pgoVersionFile = Join-Path $PgoDir "llvm_version.txt"
$PgoOn = (Test-Path $pgoVersionFile) -and ((Get-Content -Raw $pgoVersionFile).Trim() -eq $clangVersion)
if (-not $PgoOn -and ((Test-Path $GamePgo) -or (Test-Path $GpuPgo))) {
    Write-Host "The PGO profiles in pgo\ were recorded with another compiler; building without PGO."
}

# ---------------------------------------------------------------------------
# 2. Extract the game from your disc image
# ---------------------------------------------------------------------------
if (-not (Test-Path (Join-Path $GameDir "default.xex"))) {
    if (-not $Iso) {
        Write-Host "`nSelect your Saints Row (Xbox 360) disc image (.iso)." -ForegroundColor Yellow
        try {
            Add-Type -AssemblyName System.Windows.Forms
            $dlg = New-Object System.Windows.Forms.OpenFileDialog
            $dlg.Filter = "Xbox 360 disc image (*.iso)|*.iso|All files (*.*)|*.*"
            $dlg.Title = "Select your Saints Row disc image"
            if ($dlg.ShowDialog() -eq [System.Windows.Forms.DialogResult]::OK) { $Iso = $dlg.FileName }
        } catch { }
        if (-not $Iso) { $Iso = (Read-Host "Path to your Saints Row .iso").Trim('"') }
    }
    if (-not (Test-Path $Iso)) { Fail "Disc image not found: $Iso" }

    Step "Building the disc image extractor"
    $extractor = Join-Path $Build "xiso_extract.exe"
    Run $ClangXX @("-std=c++17", "-O2", "-o", $extractor, (Join-Path $Root "tools\xiso_extract\xiso_extract.cpp"))

    Step "Extracting the game from $Iso (about 6 GB)"
    Remove-Item -Recurse -Force -ErrorAction SilentlyContinue $GameDir
    Run $extractor @($Iso, $GameDir,
        "--skip-name", "`$SystemUpdate", "--skip-name", "layer1filler.bin", "--skip-name", "layer2filler.bin")
    if (-not (Test-Path (Join-Path $GameDir "default.xex"))) {
        Fail "The disc image does not contain default.xex - is this an Xbox 360 game disc?"
    }
} else {
    Write-Host "Game files already extracted to dist\game - skipping extraction."
}

# The hooks in this project are tied to one specific build of the game.
$knownXex = "C2646093FF3926141FCF4FD630E876873D1CAECE"   # Saints Row (World), disc version
$xexHash = (Get-FileHash -Algorithm SHA1 (Join-Path $GameDir "default.xex")).Hash
if ($xexHash -ne $knownXex) {
    Write-Host ("WARNING: your default.xex (SHA-1 $xexHash) is not the version this port was made " +
                "for. The build may fail or the game may not run correctly.") -ForegroundColor Yellow
}

# ---------------------------------------------------------------------------
# 3. ReXGlue SDK (runtime + recompiler), patched for Saints Row
# ---------------------------------------------------------------------------
if (-not (Test-Path $SdkPatches)) { Fail "The SDK patches ($SdkPatches) are missing. Download Saints Reborn again." }
$series = @(SortByName (Get-ChildItem -Directory -Force $SdkPatches) | ForEach-Object {
    $topic = $_
    SortByName (Get-ChildItem -File -Force $topic.FullName | Where-Object { $_.Extension -eq ".patch" }) | ForEach-Object {
        [pscustomobject]@{ Topic = $topic.Name; File = $_ }
    }
})
$seriesKey = TextHash (($series | ForEach-Object { "$($_.Topic)/$($_.File.Name) $(FileHash $_.File.FullName)" }) -join "`n")
$sdkKey = "$SdkCommit $seriesKey $toolchainKey"
if ($PgoOn -and (Test-Path $GpuPgo)) { $sdkKey += " " + (FileHash $GpuPgo) }
if (-not (Done "sdk" $sdkKey)) {
    # A clone made for another SDK version is made again: checkout leaves the
    # submodule folders the old version had (v0.15 dropped eight and renamed
    # thirdparty\vulkan-headers to Vulkan-Headers), and the SDK's configure
    # stops on any thirdparty folder it does not know.
    if (Test-Path (Join-Path $SdkSrc ".git")) {
        Remove-Item -Force -ErrorAction SilentlyContinue (Join-Path $SdkSrc ".git\index.lock")
        $known = @(& git -C $SdkSrc ls-tree --name-only $SdkCommit -- thirdparty/ 2>$null)
        $stale = $LASTEXITCODE -ne 0
        if (-not $stale -and (Test-Path (Join-Path $SdkSrc "thirdparty"))) {
            $stale = @(Get-ChildItem -Directory -Force (Join-Path $SdkSrc "thirdparty") |
                Where-Object { $known -cnotcontains "thirdparty/$($_.Name)" }).Count -gt 0
        }
        if ($stale) {
            Step "Removing the ReXGlue SDK download of another SDK version"
            if (-not (RemoveFolder $SdkSrc)) { Fail "Could not delete $SdkSrc. Close programs that use it and run setup again." }
        }
    }
    if (-not (Test-Path (Join-Path $SdkSrc ".git"))) {
        Step "Downloading the ReXGlue SDK"
        # autocrlf off so the patch series (LF) applies cleanly. A second try
        # when the connection drops during the long download.
        & git clone -c core.autocrlf=false $SdkRepo $SdkSrc
        if ($LASTEXITCODE -ne 0) {
            if (-not (RemoveFolder $SdkSrc)) { Fail "Could not delete $SdkSrc. Close programs that use it and run setup again." }
            Write-Host "The download stopped; trying once more."
            Run "git" @("clone", "-c", "core.autocrlf=false", $SdkRepo, $SdkSrc)
        }
    }
    Push-Location $SdkSrc
    try {
        Step "Checking out ReXGlue SDK $($SdkCommit.Substring(0, 7)) and its dependencies"
        # A patch series an earlier run stopped in the middle of.
        $rebase = Join-Path $SdkSrc ".git\rebase-apply"
        if (Test-Path $rebase) {
            & git am --abort 2>$null
            if ($LASTEXITCODE -ne 0) { & git am --quit 2>$null }
            Remove-Item -Recurse -Force -ErrorAction SilentlyContinue $rebase
        }
        Run "git" @("-c", "advice.detachedHead=false", "checkout", "--force", "-B", "saints-reborn/sdk", $SdkCommit)
        # Files an older version of the patches added (checkout --force leaves
        # them), or the new patches can't create them again.
        & git clean -fdq -- include src resources cmake tools tests docs
        # Shallow submodules save several GB; fall back to full history if a
        # server refuses to serve a pinned commit shallowly.
        & git submodule update --init --recursive --force --depth 1
        if ($LASTEXITCODE -ne 0) {
            Run "git" @("submodule", "update", "--init", "--recursive", "--force")
        }

        # Git on Windows checks libmspack's symlinked sources out as small text
        # files containing the link target; replace them with the real files.
        $mspack = Join-Path $SdkSrc "thirdparty\libmspack\cabextract\mspack"
        if (Test-Path $mspack) {
            Get-ChildItem -Path $mspack -File | Where-Object { $_.Length -lt 300 } | ForEach-Object {
                $text = (Get-Content -Raw $_.FullName).Trim()
                if ($text -match '^(\.\./)+[\w./\\-]+$') {
                    $target = [System.IO.Path]::GetFullPath((Join-Path $_.DirectoryName $text))
                    if (Test-Path $target) { Copy-Item -Force $target $_.FullName }
                }
            }
        }

        # One commit per patch, made by setup with the patch's own date, so the
        # SDK commit is the same on every PC: no signing, no hooks, setup's own
        # committer whatever the PC's git settings are.
        $noHooks = Join-Path $Build "git-no-hooks"
        New-Item -ItemType Directory -Force -Path $noHooks | Out-Null
        $env:GIT_COMMITTER_NAME = "Saints Reborn setup"
        $env:GIT_COMMITTER_EMAIL = "setup@saintsreborn.invalid"
        Remove-Item Env:GIT_COMMITTER_DATE -ErrorAction SilentlyContinue
        foreach ($topic in ($series | Group-Object Topic)) {
            Step "Applying the Saints Row SDK patches: $($topic.Name) ($($topic.Count))"
            & git -c commit.gpgSign=false -c "core.hooksPath=$noHooks" -c "user.name=Saints Reborn setup" `
                -c "user.email=setup@saintsreborn.invalid" `
                am --keep-cr --whitespace=nowarn --committer-date-is-author-date @($topic.Group | ForEach-Object { $_.File.FullName })
            if ($LASTEXITCODE -ne 0) {
                & git am --abort 2>$null
                if ($LASTEXITCODE -ne 0) { & git am --quit 2>$null }
                Remove-Item -Recurse -Force -ErrorAction SilentlyContinue $rebase
                Fail "The SDK patches in $($topic.Name) do not apply. Try deleting the build folder and running setup again."
            }
        }

        Step "Building the ReXGlue SDK (this takes a while)"
        $sdkArgs = @("--preset", "win-amd64", "-DCMAKE_INSTALL_PREFIX=$(CMakePath $SdkInstall)",
            "-DCMAKE_C_COMPILER=$(CMakePath $Clang)", "-DCMAKE_CXX_COMPILER=$(CMakePath $ClangXX)")
        if ($PgoOn -and (Test-Path $GpuPgo)) { $sdkArgs += @("-DREX_GPU_PGO=use", "-DREX_GPU_PGO_PROFILE=$(CMakePath $GpuPgo)") }
        Run "cmake" $sdkArgs
        Run "cmake" @("--build", "out/build/win-amd64", "--target", "install", "--config", "Release", "-j", "$BuildJobs")
    } finally {
        Pop-Location
    }
    MarkDone "sdk" $sdkKey
} else {
    Write-Host "ReXGlue SDK already built - skipping."
}

# ---------------------------------------------------------------------------
# 4. Build saintsrow.exe. The build recompiles default.xex (PowerPC -> C++)
#    first; it redoes that by itself when the manifest or the game changes.
# ---------------------------------------------------------------------------
# A new SDK: start the game build over, so the code is generated again by the
# new recompiler and nothing built against the old SDK is kept. (Marked at
# once: a build that stops half way goes on from there next time.)
if (-not (Done "game" $sdkKey)) {
    if (-not (RemoveFolder $GameBuild)) { Fail "Could not delete $GameBuild. Close programs that use it and run setup again." }
    MarkDone "game" $sdkKey
}
Step "Building Saints Reborn (recompiles default.xex, then compiles ~34,000 functions; expect 15-60 minutes)"
$env:REXSDK = $SdkInstall
$gameArgs = @("-S", (Join-Path $Root "project"), "-B", $GameBuild, "-G", "Ninja",
    "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_C_COMPILER=$(CMakePath $Clang)", "-DCMAKE_CXX_COMPILER=$(CMakePath $ClangXX)",
    "-Drexglue_DIR=$(CMakePath (Join-Path $SdkInstall 'lib\cmake\rexglue'))",
    # Only this folder's SDK: never one another install registered with CMake.
    "-DCMAKE_FIND_PACKAGE_NO_PACKAGE_REGISTRY=ON")
# SR_CPU_LEVEL=auto (the default): built for this PC's CPU, so older CPUs
# (no AVX2, e.g. 2012 laptops) get a build that runs on them.
if ($PgoOn -and (Test-Path $GamePgo)) { $gameArgs += @("-DSR_PGO=use", "-DSR_PGO_PROFILE=$(CMakePath $GamePgo)") }
# Always set: a build folder configured with -Eos once would otherwise keep it.
if ($EosOn) { $gameArgs += "-DSR_EOS=$(CMakePath $Eos)" } else { $gameArgs += "-DSR_EOS=" }
Run "cmake" $gameArgs
Run "cmake" @("--build", $GameBuild, "-j", "$BuildJobs")

Step "Copying the game to dist"
# The online pack files describe the build in dist, which changes now: gone
# until the online step below (the build's own co-op DLL is Epic-less, and only
# the pack brings SaintsRebornOnline.dll).
Remove-Item -Force -ErrorAction SilentlyContinue (Join-Path $Dist "online_pack.txt"), (Join-Path $Dist "online_pack_wanted.txt")
try {
    # The mod loader first: it is the program most often still open.
    Copy-Item -Force -ErrorAction Stop (Join-Path $GameBuild "WhompaysModLoader.exe") $Dist
    Copy-Item -Force -ErrorAction Stop (Join-Path $GameBuild "saintsrow.exe") $Dist
    # The SDK's modules (rexkernel.dll, rexgpu-xenos-d3d12.dll, SDL3.dll, ...),
    # which the build also put next to saintsrow.exe. rexruntime.dll and
    # rexgpu-xenos.dll were the runtime of SDK v0.10 and are not used any more.
    Remove-Item -Force -ErrorAction SilentlyContinue (Join-Path $Dist "rexruntime.dll"), (Join-Path $Dist "rexgpu-xenos.dll")
    Copy-Item -Force -ErrorAction Stop (Join-Path $SdkInstall "bin\*.dll") $Dist

    # Whompay's Mod Loader: the mods folder, bundled mods and examples (off by default).
    $ModsDir = Join-Path $Dist "mods"
    New-Item -ItemType Directory -Force -Path $ModsDir | Out-Null
    $bundled = @(Get-ChildItem -Directory (Join-Path $Root "modding\examples")) +
               @(Get-ChildItem -Directory (Join-Path $Root "modding\mods"))
    foreach ($example in $bundled) {
        $target = Join-Path $ModsDir $example.Name
        New-Item -ItemType Directory -Force -Path $target | Out-Null
        Copy-Item -Recurse -Force -ErrorAction Stop -Exclude "*.c","*.cpp","*.ps1" (Join-Path $example.FullName "*") $target
    }
    Copy-Item -Force -ErrorAction Stop (Join-Path $GameBuild "ExampleNative.dll") (Join-Path $ModsDir "ExampleNative")
    Copy-Item -Force -ErrorAction Stop (Join-Path $GameBuild "WhompaysTrainer.dll") (Join-Path $ModsDir "WhompaysTrainer")

    # Built-in parts (the Saints Reborn logo, first person, co-op, multiplayer): always on, not in the mod list.
    $CoreDir = Join-Path $Dist "core"
    foreach ($part in Get-ChildItem -Directory (Join-Path $Root "core")) {
        $target = Join-Path $CoreDir $part.Name
        New-Item -ItemType Directory -Force -Path $target | Out-Null
        Copy-Item -Recurse -Force -ErrorAction Stop -Exclude "*.png","*.py","*.c","*.cpp","*.h","*.ps1","*.bak*","join_ip.txt" (Join-Path $part.FullName "*") $target
    }
    # Co-op: the DLL, join_ip.txt (kept when it's there) and, when set up, Epic.
    $CoopDir = Join-Path $CoreDir "WhompaysCoop"
    Copy-Item -Force -ErrorAction Stop (Join-Path $GameBuild "WhompaysCoop.dll") $CoopDir
    if (-not (Test-Path (Join-Path $CoopDir "join_ip.txt"))) {
        # Co-op was a mod before it was built in: keep an older install's join code / IP.
        $oldJoin = Join-Path $ModsDir "WhompaysCoop\join_ip.txt"
        if (Test-Path $oldJoin) { Copy-Item -ErrorAction Stop $oldJoin $CoopDir }
        else { Copy-Item -ErrorAction Stop (Join-Path $Root "core\WhompaysCoop\join_ip.txt") $CoopDir }
    }
    if ($EosOn) {
        New-Item -ItemType Directory -Force -Path (Join-Path $CoopDir "eos") | Out-Null
        Copy-Item -Force -ErrorAction Stop (Join-Path $Eos "SDK\Bin\EOSSDK-Win64-Shipping.dll") (Join-Path $CoopDir "eos")
        if (Test-Path (Join-Path $Eos "eos.ini")) { Copy-Item -Force -ErrorAction Stop (Join-Path $Eos "eos.ini") $CoopDir }
        # The Epic part of the online layer, which saintsrow.exe loads from its folder.
        Copy-Item -Force -ErrorAction Stop (Join-Path $GameBuild "SaintsRebornOnline.dll") $Dist
    }
} catch {
    Fail "Could not copy the game to dist ($($_.Exception.Message)). If Saints Reborn is running, close it and run setup again."
}

# Keyboard/mouse button pictures, made from your own game files (they contain
# parts of the game's textures, so they are not part of the download).
Step "Making the keyboard/mouse button pictures"
& (Join-Path $GameBuild "glyphgen.exe") (Join-Path $GameDir "packfiles") (Join-Path $Root "tools\glyphgen\art.txt") (Join-Path $Dist "kbm_ui.bin")
if ($LASTEXITCODE -ne 0) {
    Write-Host "Warning: the keyboard/mouse button pictures could not be made; the game will show controller buttons." -ForegroundColor Yellow
}

# Clothes fix: new bone weights for a few models, worked out from your own game files.
Step "Making the clothes fix"
& (Join-Path $GameBuild "clothesfix.exe") (Join-Path $GameDir "packfiles") (Join-Path $Dist "core\ClothesFix\clothes.bin")
if ($LASTEXITCODE -ne 0) {
    Write-Host "Warning: the clothes fix could not be made; clothes stay as in the original game." -ForegroundColor Yellow
}

# Online play over Epic (PLAYERS list, online lobbies, invites, chat, co-op by
# join code): the Epic SDK and the game's Epic IDs can't be in the public
# repository, so a ready-made online pack is downloaded from the GitHub release
# "online-pack" (scripts\online_pack.ps1; the mod loader retries it when the
# download fails). Installed only when it was built from exactly this source.
if (-not $EosOn) {
    Step "Online play (Epic)"
    . (Join-Path $Root "scripts\online_stamp.ps1")
    & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $Root "scripts\online_pack.ps1") `
        -Root $Root -Dist $Dist -Wanted (Get-OnlineStamp $Root $SdkCommit)
    $global:LASTEXITCODE = 0  # online play off is not a setup failure
}

Stop-Transcript | Out-Null
Write-Host "`nDone! Run dist\WhompaysModLoader.exe to choose mods and play, or dist\saintsrow.exe to play directly." -ForegroundColor Green
Write-Host "F11 toggles fullscreen. See README.md for options."
if (-not $NoPause) { Read-Host "Press Enter to close" | Out-Null }
