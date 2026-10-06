# Akao Sequencer — run the whole verification suite in BOTH configurations.
#
# Why this exists. On 2026-10-04 the encoder gate `gate_g2_akao_roundtrip` was green in
# Release and fast-failed with 0xC0000409 in Debug. The cause was an out-of-bounds read of
# `Event::raw` in `emit()`: in Release it read adjacent memory and the encoder happened to
# reject the event, so the gate passed; in Debug it tripped the /GS stack cookie. A single
# configuration therefore reported "green" for eight rounds while the shipped tools carried a
# memory error.
#
# So "the gates pass" is only meaningful as "the gates pass in Release AND Debug". This script
# is that sentence, executable.
#
#   pwsh -File tools/verify_both.ps1
#
# Exit code 0 = both configurations built and passed. Anything else = a real failure, printed.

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
  Write-Host "warning: $fixtures is absent, so the fixture gates will report SKIP rather than run." -ForegroundColor Yellow
}
$fixtureArg = (Join-Path $repo 'FF7PSF') -replace '\\', '/'

function Invoke-Step([string]$what, [string]$command) {
  Write-Host "  $what" -ForegroundColor DarkGray
  $output = cmd /c "`"$vcvars`" >nul 2>&1 && $command 2>&1"
  return @{ Output = $output; Code = $LASTEXITCODE }
}

$failures = @()

foreach ($config in 'Release', 'Debug') {
  $dir = Join-Path $repo "build-verify-$($config.ToLower())"
  Write-Host "=== $config ($dir) ===" -ForegroundColor Cyan

  $configure = "`"$cmake`" -S `"$repo`" -B `"$dir`" -G Ninja -DCMAKE_MAKE_PROGRAM=`"$ninja`" " +
               "-DCMAKE_BUILD_TYPE=$config -DAKSEQ_NO_AUDIO=OFF -DAKSEQ_NO_CHIP=OFF " +
               "-DAKSEQ_FIXTURE_DIR=`"$fixtureArg`""
  $step = Invoke-Step 'configure' $configure
  if ($step.Code -ne 0) {
    $failures += "$config configure failed"; $step.Output | Select-Object -Last 12; continue
  }

  $step = Invoke-Step 'build' "`"$cmake`" --build `"$dir`""
  # A warning is not a failure, but it is worth seeing: /W4 is on and the project is kept clean.
  $warnings = $step.Output | Select-String -Pattern ': warning ' | Select-Object -First 5
  if ($warnings) { Write-Host "  warnings:" -ForegroundColor Yellow; $warnings | ForEach-Object { Write-Host "    $_" } }
  if ($step.Code -ne 0) {
    $failures += "$config build failed"
    $step.Output | Select-String -Pattern ': error ' | Select-Object -First 12
    continue
  }

  $step = Invoke-Step 'ctest' "`"$cmake`" -E chdir `"$dir`" ctest"
  $summary = $step.Output | Select-String -Pattern 'tests passed|Failed|Exception'
  $summary | ForEach-Object { Write-Host "  $_" }
  if ($step.Code -ne 0) { $failures += "$config tests failed" }

  # A skipped test is not a pass (dossier L-9). Surface SKIPs rather than letting them read green.
  $skips = $step.Output | Select-String -Pattern 'SKIP|Not Run|\*\*\*Skipped'
  if ($skips) {
    Write-Host "  SKIPPED tests present - a skip is not a pass:" -ForegroundColor Yellow
    $skips | Select-Object -First 5 | ForEach-Object { Write-Host "    $_" }
  }
}

# The GUI smoke test is NOT run here, and that is a measured decision rather than an oversight.
#
# It was added to this gate, and it made the gate flaky. Three consecutive runs of the SAME build with
# the SAME command produced three different outcomes:
#
#   run 1: "the click did not even move the listbox selection"
#   run 2: "the export after an edit produced no file" + "the export after undo produced no file"
#   run 3: PASS, all 53 steps
#
# Different symptoms from identical input is a timing problem: the script sleeps fixed amounts and the
# application does work asynchronously, so a step occasionally runs before the previous one has landed.
# That is fixable, and it is worth fixing - the smoke test is the only end-to-end cover for the song
# list, and it caught a real bug there. But a test that fails at random is worse than no test at all,
# because it teaches whoever runs the gate to ignore a red result.
#
# Run it deliberately, and read the output:
#
#   pwsh -File tools/smoke_app.ps1
#
# When its steps are made to wait on state rather than on the clock, put it back in this gate.

Write-Host ''
if ($failures.Count -eq 0) {
  Write-Host 'PASS: Release and Debug both built and passed.' -ForegroundColor Green
  exit 0
}
Write-Host 'FAIL:' -ForegroundColor Red
$failures | ForEach-Object { Write-Host "  - $_" -ForegroundColor Red }
exit 1
