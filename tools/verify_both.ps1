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

  # DELETE THE ARTEFACTS BEFORE BUILDING. A build that fails, or that ninja skips, leaves the PREVIOUS
  # exe in place - and the next ctest run then tests the old binary and reports it as a product defect.
  # That happened three separate times in one day, from three different people: a Release-only
  # "playback_window failure" that printed a test NAME ABSENT FROM THE TREE, a partial --clean-first, and
  # a Copy-Item restore that preserved an old mtime. In a shared build tree this is the single largest
  # source of numbers that look like results and are not.
  #
  # Deleting first means a build that did not really happen leaves NOTHING to test, so ctest fails
  # loudly. A missing binary is an honest failure; a stale one is a lie that looks green.
  Get-ChildItem (Join-Path $dir 'tests') -Filter '*.exe' -ErrorAction SilentlyContinue |
    Remove-Item -Force -ErrorAction SilentlyContinue
  # Force the APPLICATION to relink, so the smoke runs a binary built from the current sources rather than
  # a stale one. The target is the Qt shell now; the old Win32 app/akseq.exe is no longer built by default.
  Remove-Item (Join-Path $dir 'ui\akseq-qt.exe') -Force -ErrorAction SilentlyContinue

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

# The GUI smoke test, driving the REAL application window.
#
# It came OUT of this gate once, because it made the gate flaky: three runs of the same build with the
# same command gave three different outcomes - a click that did not move the selection, exports that
# produced no file, and a clean pass. The cause was fixed sleeps standing in for "the application has
# handled that", which fails under load.
#
# Those are now polls and retries: the selection is read back and the click re-sent until it takes, and
# the export click is retried until the file appears, because the Export control is disabled until the
# song is dirty and a sleep cannot tell "not dirty yet" from "export failed". Six consecutive runs pass.
#
# It covers the song list, which is the one thing in this project reported fixed and then found not to
# be. If it goes flaky again, take it back out and fix the cause - a test that fails at random is worse
# than no test, because it teaches whoever runs the gate to ignore a red result.
Write-Host ''
Write-Host '=== GUI smoke test (the Release binary) ===' -ForegroundColor Cyan
# DO NOT SILENTLY KILL A RUNNING akseq-qt.
#
# This used to `Stop-Process -Force` any akseq it found. A kill is indistinguishable from a death in
# everything downstream, and - worse - it lets this gate END AN EXPERIMENT somebody else is running
# against the same single-instance window. That is not hypothetical: on 2026-10-06 at 07:21-07:23 a
# window-title check killed the application a stress loop was driving, and the stress loop reported the
# kill as "the application died", on whichever step it happened to be on. Three rounds of diagnosis
# followed a signature that the harness itself was manufacturing. The smoke now refuses to start a
# second driver; the gate says the same thing here rather than resolving the conflict with a kill.
$running = @(Get-Process akseq-qt -ErrorAction SilentlyContinue)
$smoke = Join-Path $repo 'tools\smoke_app.ps1'
if ($running.Count -gt 0) {
  Write-Host "  FAIL: akseq-qt (pid $($running[0].Id)) is already running." -ForegroundColor Red
  Write-Host "        Not killing it: a kill from here would be reported as the application dying." -ForegroundColor Red
  $failures += "the GUI smoke was NOT run: an akseq-qt (pid $($running[0].Id)) was already running, and killing it is not a test result"
} elseif (-not (Test-Path $smoke)) {
  $failures += 'the GUI smoke test script is missing'
} else {
  Start-Sleep -Milliseconds 400
  # THE CANONICAL BUILD IS `build-ui`, AND IT IS NOW THE ONLY ONE. This passed
  # `build-verify-release\ui\akseq-qt.exe`, a tree that has been deleted — so the smoke step would have
  # failed with "no such executable" and reported it as a failed test rather than as a stale path. The
  # migration's single-binary rule means there is exactly one path to name here.
  $smokeExe = Join-Path $repo 'build-ui\ui\akseq-qt.exe'
  if (-not (Test-Path $smokeExe)) {
    $failures += "the GUI smoke was NOT run: no akseq-qt.exe at $smokeExe (build it with run-cetra.cmd)"
  } else {
  $output = cmd /c "pwsh -NoProfile -File `"$smoke`" `"$smokeExe`" 2>&1"
  $code = $LASTEXITCODE
  $output | Select-String -Pattern 'smoke: PASS|smoke: FAIL|survived all' |
    ForEach-Object { Write-Host "  $_" }
  if ($code -ne 0) {
    $failures += "the GUI smoke test failed (exit $code)"
    # THE TAIL, NOT A SEARCH FOR THE WORD "FAIL". A step that THROWS prints no FAIL line at all - it
    # prints a PowerShell exception - so filtering the output for 'FAIL' showed nothing and the gate
    # reported only "the GUI smoke test failed". Every diagnosis in the two rounds before this one was
    # made without the actual message, which is the whole reason they were guesses.
    $tail = @($output) | Where-Object { "$_".Trim().Length -gt 0 } | Select-Object -Last 10
    if ($tail.Count -eq 0) { Write-Host "    (the smoke script produced no output at all)" }
    $tail | ForEach-Object { Write-Host "    $_" }
  }
  }
}

Write-Host ''
if ($failures.Count -eq 0) {
  Write-Host 'PASS: Release and Debug both built and passed.' -ForegroundColor Green
  exit 0
}
Write-Host 'FAIL:' -ForegroundColor Red
$failures | ForEach-Object { Write-Host "  - $_" -ForegroundColor Red }
exit 1
