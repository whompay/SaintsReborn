# SDK v0.15 port: build environment (dot-source it).
# VS 2022 Build Tools give the MSVC libraries, the Windows SDK, CMake and Ninja;
# LLVM 22 comes first on PATH because rexglue v0.15 refuses Clang < 22 on Windows.
# Default LLVM: the one setup.ps1 downloads (build\toolchain\llvm-22.1.8).
param([string]$Llvm = $(if ($env:SR_LLVM) { $env:SR_LLVM } else { Join-Path $PSScriptRoot "..\..\build\toolchain\llvm-22.1.8" }))

# Stop on errors while setting up, then give the caller its own setting back
# (this file is dot-sourced; the VS shell prints a harmless "vswhere" error).
$srEnvCallerEap = $ErrorActionPreference
$ErrorActionPreference = "Stop"
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw "Visual Studio 2022 (C++ build tools) not found" }
Import-Module (Join-Path $vs "Common7\Tools\Microsoft.VisualStudio.DevShell.dll")
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments "-arch=x64 -host_arch=x64" | Out-Null

if (-not (Test-Path (Join-Path $Llvm "bin\clang++.exe"))) { throw "LLVM not found in $Llvm (set SR_LLVM)" }
$env:PATH = (Join-Path $Llvm "bin") + ";" + $env:PATH

$LogicalCpus = [Environment]::ProcessorCount
$RamGB = [math]::Floor((Get-CimInstance Win32_ComputerSystem).TotalPhysicalMemory / 1GB)
$global:BuildJobs = [math]::Max(1, [math]::Min($LogicalCpus, [math]::Floor($RamGB / 2)))
Write-Host ("clang: " + ((& clang++ --version) | Select-Object -First 1))
Write-Host "Build jobs: $BuildJobs ($LogicalCpus CPU threads, $RamGB GB RAM)"
$ErrorActionPreference = $srEnvCallerEap
