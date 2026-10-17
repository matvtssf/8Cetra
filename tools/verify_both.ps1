# 8Cetra — run the verification suite in BOTH configurations, and verify what each one actually built.
#
# Why this exists. On 2026-10-04 gate_g2_akao_roundtrip was green in Release and crashed in Debug with a
# /GS stack cookie: an out-of-bounds read that Release happened to survive. "The gates pass" is only
# meaningful as "the gates pass in Release AND Debug", so this script is that sentence, executable.
#
# AUDIT 04 B-04 / S-07: the previous version configured both trees WITHOUT a Qt kit. `ui/CMakeLists.txt`
# returns quietly when Qt6 is absent, so neither tree contained the shell (or gate_mcp_transport, which
# skips itself in that case) -- and the script then smoked build-ui, a tree it had not touched, and ended
# with "PASS: Release and Debug both built and passed". It also drove every step through
# `cmd /c vcvars64.bat`, which is exactly the batch-file dependency run-cetra.ps1 exists to avoid.
#
# This version:
#   * loads the toolchain with tools/devshell.ps1 (in-process, no .bat, no cmd);
#   * resolves a Qt 6 kit and passes it as CMAKE_PREFIX_PATH;
#   * asserts `ui/akseq-qt.exe` exists in EACH freshly built tree, so a shell-less tree is a failure;
#   * runs ctest with --output-on-failure in both trees;
#   * runs the GUI smoke against the Release binary THIS RUN built, not build-ui;
#   * names exactly what was and was not exercised in the final line.
#
#   pwsh -File tools/verify_both.ps1
#
# Exit 0 = both configurations configured with Qt, built, ctest passed, both shells exist, GUI smoke passed.

$ErrorActionPreference = 'Stop'

$repo = Split-Path -Parent $PSScriptRoot
. (Join-Path $repo 'tools\devshell.ps1') | Out-Null

foreach ($tool in 'cmake.exe', 'ninja.exe', 'ctest.exe', 'cl.exe') {
  if (-not (Get-Command $tool -ErrorAction SilentlyContinue)) {
    throw "missing build tool: $tool (tools/devshell.ps1 should have put it on PATH)"
  }
}

# --- the Qt kit, resolved once, the same way package_dist.ps1 does ------------------------------------
$qt = $env:QTDIR
if (-not $qt -or -not (Test-Path (Join-Path $qt 'lib\cmake\Qt6'))) {
  $qt = $null
  foreach ($candidate in @('C:\Qt\6.12.0\win64_msvc2022_64', 'C:\Qt\6.12.0\msvc2022_64')) {
    if (Test-Path (Join-Path $candidate 'lib\cmake\Qt6')) { $qt = $candidate; break }
  }
}
if (-not $qt) {
  throw "no Qt 6 kit found. Set QTDIR (or install 6.12.0 under C:\Qt); the shell and gate_mcp_transport " +
        "cannot be built without it, and a tree without them must not be reported as verified."
}
$qtArg = $qt -replace '\\', '/'
Write-Host "verify_both: Qt = $qt" -ForegroundColor DarkGray

$fixtures = Join-Path $repo 'FF7PSF'
if (-not (Test-Path $fixtures)) {
  Write-Host "warning: $fixtures is absent, so the fixture gates will report SKIP rather than run." -ForegroundColor Yellow
}
$fixtureArg = $fixtures -replace '\\', '/'

$failures = @()
$testCounts = @{}

foreach ($config in 'Release', 'Debug') {
  $dir = Join-Path $repo "build-verify-$($config.ToLower())"
  Write-Host "=== $config ($dir) ===" -ForegroundColor Cyan

  # QUOTE EVERY -D VALUE. PowerShell passed `-DCMAKE_BUILD_TYPE=$config` LITERALLY in argument mode: CMake
  # recorded CMAKE_BUILD_TYPE as the string "$config", generated `rule ..._$config` in rules.ninja, and every
  # build died with "expected newline". The first rewritten run reproduced exactly that; quoting makes the
  # variable expand (and the post-configure assertion below catches a recurrence).
  & cmake -S $repo -B $dir -G Ninja "-DCMAKE_BUILD_TYPE=$config" `
      "-DCMAKE_PREFIX_PATH=$qtArg" "-DAKSEQ_NO_AUDIO=OFF" "-DAKSEQ_NO_CHIP=OFF" `
      "-DAKSEQ_FIXTURE_DIR=$fixtureArg"
  if ($LASTEXITCODE -ne 0) { $failures += "$config configure failed"; continue }
  $cachedType = Select-String -Path (Join-Path $dir 'CMakeCache.txt') -Pattern '^CMAKE_BUILD_TYPE:STRING=(.+)$' |
                Select-Object -Last 1
  if (-not $cachedType -or $cachedType.Matches[0].Groups[1].Value.Trim() -ne $config) {
    $failures += "$config configure produced CMakeCache CMAKE_BUILD_TYPE '$($cachedType.Matches[0].Groups[1].Value)'"
    continue
  }

  # DELETE THE ARTEFACTS BEFORE BUILDING (kept from the previous script, and still right): a build that
  # fails or is skipped leaves the PREVIOUS exe in place, and the next ctest then tests old code and
  # reports it as a product defect. A missing binary is an honest failure; a stale one is a green lie.
  Get-ChildItem (Join-Path $dir 'tests') -Filter '*.exe' -ErrorAction SilentlyContinue |
    Remove-Item -Force -ErrorAction SilentlyContinue
  Remove-Item (Join-Path $dir 'ui\akseq-qt.exe') -Force -ErrorAction SilentlyContinue

  & cmake --build $dir
  if ($LASTEXITCODE -ne 0) { $failures += "$config build failed"; continue }

  # A TREE WITHOUT THE SHELL IS NOT A VERIFIED TREE. This is the assertion the old script lacked.
  $exe = Join-Path $dir 'ui\akseq-qt.exe'
  if (-not (Test-Path $exe)) {
    $failures += "${config}: ui/akseq-qt.exe was not produced (Qt not found by configure?)"
    continue
  }

  # The test count is part of the evidence: "passed" means nothing without knowing how many ran.
  $list = & ctest --test-dir $dir -N 2>&1
  $countLine = ($list | Select-String -Pattern 'Total Tests:\s*(\d+)' | Select-Object -Last 1)
  $testCounts[$config] = if ($countLine) { [int]$countLine.Matches[0].Groups[1].Value } else { 0 }

  & ctest --test-dir $dir --output-on-failure
  if ($LASTEXITCODE -ne 0) { $failures += "$config ctest failed"; continue }

  Write-Host "  ${config}: shell built, $($testCounts[$config]) tests passed" -ForegroundColor DarkGray
}

# --- the GUI smoke, against the Release binary THIS RUN built ----------------------------------------
Write-Host ''
Write-Host '=== GUI smoke (the Release binary built by this run) ===' -ForegroundColor Cyan
$running = @(Get-Process akseq-qt -ErrorAction SilentlyContinue)
$smoke = Join-Path $repo 'tools\smoke_app.ps1'
$smokeExe = Join-Path $repo 'build-verify-release\ui\akseq-qt.exe'
if ($running.Count -gt 0) {
  # NEVER KILL A RUNNING INSTANCE: a kill is indistinguishable from a crash downstream and can end someone
  # else's experiment. Refuse and report instead.
  $failures += "the GUI smoke was NOT run: an akseq-qt (pid $($running[0].Id)) was already running, and " +
               "killing it is not a test result"
} elseif (-not (Test-Path $smoke)) {
  $failures += 'the GUI smoke test script is missing'
} elseif (-not (Test-Path $smokeExe)) {
  $failures += "the GUI smoke was NOT run: no Release shell at $smokeExe"
} else {
  $output = & pwsh -NoProfile -File $smoke $smokeExe 2>&1
  $code = $LASTEXITCODE
  $output | Select-String -Pattern 'smoke: PASS|smoke: FAIL|survived all' | ForEach-Object { Write-Host "  $_" }
  if ($code -ne 0) {
    $failures += "the GUI smoke test failed (exit $code)"
    $tail = @($output) | Where-Object { "$_".Trim().Length -gt 0 } | Select-Object -Last 10
    if ($tail.Count -eq 0) { Write-Host '    (the smoke script produced no output at all)' }
    $tail | ForEach-Object { Write-Host "    $_" }
  }
}

Write-Host ''
if ($failures.Count -eq 0) {
  $r = $testCounts['Release']
  $d = $testCounts['Debug']
  Write-Host ("PASS: Release and Debug both configured with Qt, built, ctest passed " +
              "(Release $r tests, Debug $d tests), both shells exist, GUI smoke passed on the Release binary.") -ForegroundColor Green
  exit 0
}
Write-Host 'FAIL:' -ForegroundColor Red
$failures | ForEach-Object { Write-Host "  - $_" -ForegroundColor Red }
exit 1
