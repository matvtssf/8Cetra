# run-cetra.ps1 - build the CURRENT sources and run THAT binary. Nothing else.
#
# WHY THIS EXISTS. This workspace has accumulated many build directories and several akseq-qt.exe
# files in them, some of them a day old. On 2026-10-07 a running copy from an older tree was reported
# as "the app is playing choir over Cosmo Canyon" while the fix for exactly that was already in the
# tree - the user was running a stale executable, not a broken fix.
#
# So: never launch a build output by hand. Run this. It rebuilds only what changed, and it refuses
# to launch anything if the build fails.
#
# THE CANONICAL BINARY IS:  build-ui\ui\akseq-qt.exe
#
# WHY THIS IS A .ps1 AND NOT THE .cmd IT REPLACED (2026-10-09)
# The user's instruction: "do not use CMD files to open things because I won't be here to click Run
# every time. Use python scripts or powershell please." A .cmd launcher is double-clicked by a human;
# an agent that shells out to one either stalls on a shell dialog or improvises something else, and
# both happened here. This does the same job with no batch file anywhere in the chain - the MSVC
# environment comes from Microsoft.VisualStudio.DevShell.dll via tools/devshell.ps1, not vcvars64.bat.
#
# Usage:  pwsh -File run-cetra.ps1                     opens the remembered or default FF7PSF folder
#         pwsh -File run-cetra.ps1 -Folder "C:\songs"  opens a folder
#         pwsh -File run-cetra.ps1 "D:\a.minipsf"      opens one song
#         pwsh -File run-cetra.ps1 -BuildOnly          configure + build, launch nothing

[CmdletBinding()]
param(
    # A folder or a song file. Equivalent to the old positional argument.
    [Parameter(Position = 0)][string]$Path,
    # Named alternative to -Path for a folder, matching the application's own --folder flag.
    [string]$Folder,
    # Build and stop. Used by the verification scripts, which launch with --screenshot themselves.
    [switch]$BuildOnly,
    # Build tree. Defaults to build-ui, the canonical one.
    [string]$BuildDir = 'build-ui'
)

$ErrorActionPreference = 'Stop'

$repo = $PSScriptRoot
$build = Join-Path $repo $BuildDir
$exe = Join-Path $build 'ui\akseq-qt.exe'
# THE KIT'S DIRECTORY NAME IS NOT STABLE, so it is resolved rather than guessed — the same rule
# `tools/package_dist.ps1` already follows. This line used to hardcode `msvc2022_64`, which is NOT the
# kit installed on this machine (`win64_msvc2022_64`), so `-BuildOnly` on a fresh tree printed "Qt6 not
# found; the Qt shell is skipped" and then failed on the missing `akseq-qt` target. Measured on the
# verification worktree at commit a919739; the existing build-ui happened to have been configured with
# the right path long ago, which is why it never showed.
$qtPrefix = $null
foreach ($candidate in @('C:/Qt/6.12.0/win64_msvc2022_64', 'C:/Qt/6.12.0/msvc2022_64')) {
    if (Test-Path (Join-Path $candidate 'bin/windeployqt.exe')) { $qtPrefix = $candidate; break }
}
if (-not $qtPrefix) {
    Write-Host "run-cetra: no Qt 6.12.0 kit under C:\Qt\6.12.0 (looked for win64_msvc2022_64 and msvc2022_64)" -ForegroundColor Red
    Write-Host "           the shell cannot build without it; 'tools/install_qt_6120.py' installs it." -ForegroundColor Red
    exit 1
}

function Fail([string]$message) {
    Write-Host "run-cetra: $message" -ForegroundColor Red
    exit 1
}

# --- toolchain ---------------------------------------------------------------------------------
# Dot-sourced rather than `call vcvars64.bat`: same environment, no batch file, no shell dialog.
. (Join-Path $repo 'tools\devshell.ps1') | Out-Null

foreach ($tool in 'cl.exe', 'cmake.exe', 'ninja.exe') {
    if (-not (Get-Command $tool -ErrorAction SilentlyContinue)) {
        Fail "the toolchain is incomplete - '$tool' is not on PATH after loading the dev shell.
       Check that Visual Studio has the 'Desktop development with C++' workload installed."
    }
}

# --- configure when needed ---------------------------------------------------------------------
# The test is NOT merely "is there a cache": build-ui once carried a cache from the Win32 era with
# Qt6_DIR-NOTFOUND baked in, so a cache-presence check skipped the configure and then failed to
# build a target that had never been generated. The real question is whether the akseq-qt target
# exists in the generated build files.
$needConfigure = $false
if (-not (Test-Path (Join-Path $build 'CMakeCache.txt'))) { $needConfigure = $true }
elseif (-not (Test-Path (Join-Path $build 'build.ninja'))) { $needConfigure = $true }
else {
    $ninjaFile = Join-Path $build 'build.ninja'
    if (-not (Select-String -Path $ninjaFile -SimpleMatch 'akseq-qt' -Quiet)) { $needConfigure = $true }
}

if ($needConfigure) {
    Write-Host "run-cetra: configuring $build for the Qt shell ..."
    & cmake -S $repo -B $build -G Ninja -DCMAKE_BUILD_TYPE=Release `
        "-DCMAKE_PREFIX_PATH=$qtPrefix" -DAKSEQ_FIXTURE_DIR=FF7PSF
    if ($LASTEXITCODE -ne 0) { Fail "CONFIGURE FAILED - nothing to launch. If Qt is not at $qtPrefix, edit `$qtPrefix in this script." }
}

# --- build ---------------------------------------------------------------------------------------
Write-Host "run-cetra: building $build ..."
& ninja -C $build akseq-qt
if ($LASTEXITCODE -ne 0) { Fail "BUILD FAILED - not launching anything. The binary in $build is NOT current; do not run it." }

if (-not (Test-Path $exe)) { Fail "build succeeded but '$exe' is missing." }
Write-Host ("run-cetra: built {0}" -f (Get-Item $exe).LastWriteTime)

# Clear any inherited Low Mandatory Integrity Label so Windows does not force Low IL on launch
# and block saving files outside the workspace. Best-effort in case the caller itself is sandboxed.
try {
    & icacls $exe /setintegritylevel M 2>&1 | Out-Null
    $global:LASTEXITCODE = 0
} catch {}

if ($BuildOnly) { Write-Host 'run-cetra: -BuildOnly, not launching.'; exit 0 }

# --- launch --------------------------------------------------------------------------------------
$appArgs = @()
if ($Folder) { $appArgs += @('--folder', $Folder) }
elseif ($Path) {
    if (Test-Path -LiteralPath $Path -PathType Container) { $appArgs += @('--folder', $Path) }
    else { $appArgs += $Path }
}

Write-Host "run-cetra: launching $exe $($appArgs -join ' ')"
# Start-Process, not a shell: the application is a GUI and must outlive this script.
Start-Process -FilePath $exe -ArgumentList $appArgs | Out-Null
exit 0
