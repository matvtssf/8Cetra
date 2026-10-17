# Build and test the voice-layer work in its OWN tree (`build-voice`).
#
# WHY A SECOND BUILD TREE EXISTS. The other round builds and drives `build-ui`, and `build-ui` holds the
# project's one `akseq-qt.exe`. On Windows a running exe cannot be relinked, so building the voice-layer
# work against `build-ui` would either fail on a locked file or be ended mid-run by whoever is driving the
# app - which is exactly the collision the user asked to avoid. This tree is separate, so both rounds can
# build and run at the same time.
#
# IT IS TEMPORARY. Before the round reports done, `build-voice` is deleted and the work is verified in
# `build-ui`, because AGENTS.md section 5 requires ONE build tree and ONE `akseq-qt.exe` at the end.
# This tree is a workbench, not a second product.
#
#   pwsh -File tools/build_voice.ps1                 # configure + build + ctest
#   pwsh -File tools/build_voice.ps1 -SkipTest       # build only
#   pwsh -File tools/build_voice.ps1 -Target akseq_core   # build one target
#   pwsh -File tools/build_voice.ps1 -Reconfigure    # force a fresh configure
#
# Exit code 0 = configured, built with no warnings in ui/, and every test passed.
#
# NOTE ON `cmd /c vcvars64.bat`. The user's rule is that agents must not launch things through .cmd files,
# because a .cmd launcher needs a human to click Run. This is not that: it is how the MSVC environment is
# put in place for a non-interactive build, and it is the same mechanism the project's own
# `tools/verify_both.ps1` has used since it was written. Nothing here waits for a click.

param(
  [switch]$SkipTest,
  [switch]$Reconfigure,
  [string]$Target = '',
  [string]$Config = 'Release'
)

$ErrorActionPreference = 'Stop'

function Find-VsInstall {
  foreach ($edition in 'Community', 'Professional', 'Enterprise', 'BuildTools') {
    $path = "C:\Program Files\Microsoft Visual Studio\18\$edition"
    if (Test-Path (Join-Path $path 'VC\Auxiliary\Build\vcvars64.bat')) { return $path }
  }
  foreach ($root in 'C:\Program Files\Microsoft Visual Studio', 'C:\Program Files (x86)\Microsoft Visual Studio') {
    if (-not (Test-Path $root)) { continue }
    $found = Get-ChildItem $root -Directory -ErrorAction SilentlyContinue |
             ForEach-Object { Get-ChildItem $_.FullName -Directory -ErrorAction SilentlyContinue } |
             Where-Object { Test-Path (Join-Path $_.FullName 'VC\Auxiliary\Build\vcvars64.bat') } |
             Select-Object -First 1
    if ($found) { return $found.FullName }
  }
  throw "could not find a Visual Studio install with vcvars64.bat"
}

$repo = Split-Path -Parent $PSScriptRoot
$vs = Find-VsInstall
$cmake = Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
$ninja = Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe'
$vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
foreach ($tool in $cmake, $ninja, $vcvars) {
  if (-not (Test-Path $tool)) { throw "missing build tool: $tool" }
}

# THE SAME KIT `build-ui` WAS CONFIGURED WITH, read from its cache rather than hard-coded, so the two
# trees cannot silently diverge on Qt version or on where the fixtures live.
$uiCache = Join-Path $repo 'build-ui\CMakeCache.txt'
$qtPrefix = $env:QTDIR
if (-not $qtPrefix -or -not (Test-Path $qtPrefix)) {
  foreach ($candidate in @('C:/Qt/6.12.0/win64_msvc2022_64', 'C:/Qt/6.12.0/msvc2022_64')) {
    if (Test-Path $candidate) { $qtPrefix = $candidate; break }
  }
}
if (Test-Path $uiCache) {
  $hit = Select-String -Path $uiCache -Pattern '^CMAKE_PREFIX_PATH:UNINITIALIZED=(.+)$' | Select-Object -First 1
  if ($hit) { $qtPrefix = $hit.Matches[0].Groups[1].Value.Trim() }
} else {
  Write-Host "warning: build-ui/CMakeCache.txt is absent, so the Qt prefix is the script default ($qtPrefix)." -ForegroundColor Yellow
}

$fixtures = Join-Path $repo 'FF7PSF'
if (-not (Test-Path $fixtures)) {
  Write-Host "warning: $fixtures is absent, so the fixture tests will SKIP rather than run." -ForegroundColor Yellow
}
$fixtureArg = $fixtures -replace '\\', '/'

$dir = Join-Path $repo 'build-voice'

function Invoke-Step([string]$what, [string]$command) {
  Write-Host "  $what" -ForegroundColor DarkGray
  $output = cmd /c "`"$vcvars`" >nul 2>&1 && $command 2>&1"
  return @{ Output = $output; Code = $LASTEXITCODE }
}

$failures = @()

if ($Reconfigure -or -not (Test-Path (Join-Path $dir 'CMakeCache.txt'))) {
  if ($Reconfigure -and (Test-Path $dir)) {
    # AUDIT 04 S-12: this recursive delete is only ever safe because $dir is a build tree under the repo.
    # Prove that before removing it, so a future edit to $dir cannot turn the line into a workspace delete.
    $expectedPrefix = (Join-Path $repo 'build-')
    $resolvedDir = (Resolve-Path -LiteralPath $dir).Path
    if (-not $resolvedDir.StartsWith($expectedPrefix, [System.StringComparison]::OrdinalIgnoreCase)) {
      throw "refusing to recursively delete '$resolvedDir': it is not a build-* tree under $repo"
    }
    Write-Host "=== removing the old build-voice tree ===" -ForegroundColor Cyan
    Remove-Item $dir -Recurse -Force
  }
  Write-Host "=== configure ($dir, $Config) ===" -ForegroundColor Cyan
  $configure = "`"$cmake`" -S `"$repo`" -B `"$dir`" -G Ninja -DCMAKE_MAKE_PROGRAM=`"$ninja`" " +
               "-DCMAKE_BUILD_TYPE=$Config -DAKSEQ_NO_AUDIO=OFF -DAKSEQ_NO_CHIP=OFF " +
               "-DCMAKE_PREFIX_PATH=`"$qtPrefix`" " +
               "-DAKSEQ_FIXTURE_DIR=`"$fixtureArg`""
  $step = Invoke-Step 'configure' $configure
  $step.Output | Select-String -Pattern 'akseq-ui:|Qt6 not found|error' | ForEach-Object { Write-Host "    $_" }
  if ($step.Code -ne 0) {
    Write-Host 'FAIL: configure' -ForegroundColor Red
    $step.Output | Select-Object -Last 15
    exit 1
  }
}

# DELETE THE ARTEFACTS BEFORE BUILDING, for the reason `verify_both.ps1` documents: a build that fails or
# that ninja skips leaves the PREVIOUS exe in place, and the next ctest then tests the old binary and
# reports the result as a product defect. A missing binary is an honest failure; a stale one is a lie.
Get-ChildItem (Join-Path $dir 'tests') -Filter '*.exe' -ErrorAction SilentlyContinue |
  Remove-Item -Force -ErrorAction SilentlyContinue
Remove-Item (Join-Path $dir 'ui\akseq-qt.exe') -Force -ErrorAction SilentlyContinue

Write-Host "=== build ===" -ForegroundColor Cyan
$buildCmd = "`"$cmake`" --build `"$dir`""
if ($Target -ne '') { $buildCmd += " --target $Target" }
$step = Invoke-Step 'build' $buildCmd
$warnings = @($step.Output | Select-String -Pattern ': warning ')
if ($warnings.Count -gt 0) {
  # THE BAR IS ZERO WARNINGS IN ui/ (AGENTS.md section 5). Reported in full rather than truncated to
  # five, because the whole point of the bar is that a warning here has found a real bug before.
  Write-Host "  WARNINGS ($($warnings.Count)):" -ForegroundColor Yellow
  $warnings | ForEach-Object { Write-Host "    $_" -ForegroundColor Yellow }
  $failures += "$($warnings.Count) compiler warnings"
}
if ($step.Code -ne 0) {
  Write-Host 'FAIL: build' -ForegroundColor Red
  $step.Output | Select-String -Pattern ': error ' | Select-Object -First 15
  $step.Output | Select-Object -Last 8
  exit 1
}
Write-Host "  build clean" -ForegroundColor Green

if (-not $SkipTest) {
  Write-Host "=== ctest ===" -ForegroundColor Cyan
  $step = Invoke-Step 'ctest' "`"$cmake`" -E chdir `"$dir`" ctest"
  $step.Output | Select-String -Pattern 'tests passed|Failed|Exception|Total Test time' |
    ForEach-Object { Write-Host "  $_" }
  $skips = @($step.Output | Select-String -Pattern 'SKIP|Not Run|\*\*\*Skipped')
  if ($skips.Count -gt 0) {
    # A SKIP IS NOT A PASS (dossier L-9). Surfaced rather than left to read green.
    Write-Host "  SKIPPED tests present - a skip is not a pass:" -ForegroundColor Yellow
    $skips | Select-Object -First 8 | ForEach-Object { Write-Host "    $_" -ForegroundColor Yellow }
    $failures += "$($skips.Count) skipped tests"
  }
  if ($step.Code -ne 0) {
    Write-Host 'FAIL: ctest' -ForegroundColor Red
    $step.Output | Select-String -Pattern 'Failed|\*\*\*' | Select-Object -First 20
    exit 1
  }
}

Write-Host ''
if ($failures.Count -eq 0) {
  Write-Host "PASS: $Config built and tested clean in build-voice." -ForegroundColor Green
  exit 0
}
Write-Host 'FAIL:' -ForegroundColor Red
$failures | ForEach-Object { Write-Host "  - $_" -ForegroundColor Red }
exit 1
