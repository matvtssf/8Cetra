# Build and test the NES (FF1/FF2/FF3) work in its OWN tree (`build-nes`).
#
# WHY A SEPARATE TREE. `build-ui` holds the project's one `akseq-qt.exe`, and another round drives it
# continuously (see `tools/build_voice.ps1`, which exists for the same reason). On Windows a running exe
# cannot be relinked, and two concurrent ninja runs in one tree can interleave their outputs - so the NES
# codec work builds here while that round owns `build-ui`.
#
# IT IS A WORKBENCH, NOT A SECOND PRODUCT. Before the round reports done the work is verified in
# `build-ui` (AGENTS.md section 5: ONE build tree, ONE `akseq-qt.exe` at the end); this tree is where the
# core + test iteration happens, and it is configured WITHOUT the Qt shell so a full build is seconds.
#
#   pwsh -File tools/build_nes.ps1                  # build everything this tree carries + ctest
#   pwsh -File tools/build_nes.ps1 -SkipTest        # build only
#   pwsh -File tools/build_nes.ps1 -Target nes_hub  # one target
#   pwsh -File tools/build_nes.ps1 -Reconfigure     # force a fresh configure
#
# Exit code 0 = configured, built with no compiler warnings, and every test passed.
#
# NOTE ON `cmd /c vcvars64.bat`. The user's rule is that agents must not launch things through .cmd files,
# because a .cmd launcher needs a human to click Run. This is not that: it is how the MSVC environment is
# put in place for a non-interactive build, exactly as `tools/build_voice.ps1` and
# `tools/verify_both.ps1` already do. Nothing here waits for a click.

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

$fixtures = Join-Path $repo 'FF7PSF'
if (-not (Test-Path $fixtures)) {
  Write-Host "warning: $fixtures is absent, so the fixture tests will SKIP rather than run." -ForegroundColor Yellow
}
$fixtureArg = $fixtures -replace '\\', '/'

$dir = Join-Path $repo 'build-nes'

function Invoke-Step([string]$what, [string]$command) {
  Write-Host "  $what" -ForegroundColor DarkGray
  $output = cmd /c "`"$vcvars`" >nul 2>&1 && $command 2>&1"
  return @{ Output = $output; Code = $LASTEXITCODE }
}

$failures = @()

if ($Reconfigure -or -not (Test-Path (Join-Path $dir 'CMakeCache.txt'))) {
  Write-Host "=== configure ($dir, $Config, no Qt shell) ===" -ForegroundColor Cyan
  $configure = "`"$cmake`" -S `"$repo`" -B `"$dir`" -G Ninja -DCMAKE_MAKE_PROGRAM=`"$ninja`" " +
               "-DCMAKE_BUILD_TYPE=$Config -DAKSEQ_NO_AUDIO=OFF -DAKSEQ_NO_CHIP=OFF " +
               "-DAKSEQ_BUILD_WIN32_SHELL=OFF -DAKSEQ_FIXTURE_DIR=`"$fixtureArg`""
  $step = Invoke-Step 'configure' $configure
  $step.Output | Select-String -Pattern 'akseq-ui:|Qt6 not found|error' | ForEach-Object { Write-Host "    $_" }
  if ($step.Code -ne 0) {
    Write-Host 'FAIL: configure' -ForegroundColor Red
    $step.Output | Select-Object -Last 15
    exit 1
  }
}

Write-Host "=== build ===" -ForegroundColor Cyan
$buildCmd = "`"$cmake`" --build `"$dir`""
if ($Target -ne '') { $buildCmd += " --target $Target" }
$step = Invoke-Step 'build' $buildCmd
$warnings = @($step.Output | Select-String -Pattern ': warning ')
if ($warnings.Count -gt 0) {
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
  Write-Host "PASS: $Config built and tested clean in build-nes." -ForegroundColor Green
  exit 0
}
Write-Host 'FAIL:' -ForegroundColor Red
$failures | ForEach-Object { Write-Host "  - $_" -ForegroundColor Red }
exit 1
