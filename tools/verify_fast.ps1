# Fast, high-risk verification set for iteration (AGENTS section 7 still requires the FULL ctest before a release
# package). The full suite is 252 tests and takes ~12 minutes sequentially; this set is the handful that actually covers
# the playback/hub/writer surface changed most often, and it runs in well under a minute.
#
#   pwsh -File tools\verify_fast.ps1            # run the fast set on the existing build tree
#   pwsh -File tools\verify_fast.ps1 -Build     # rebuild the fast set's targets first (ninja_locked)
#
# Cover: the engine/gate checks, the Lufia + N64 playback/writer fixtures, the hub planner/round-trip, and the registry
# law. A full release run is still:
#   ctest --test-dir build-ui --output-on-failure
param(
  [switch]$Build
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root

$targets = @('unit_checks', 'gate_song_info', 'lufia_spc', 'n64_playback', 'n64_bank', 'driver_registry', 'hub_planner', 'project_roundtrip')
if ($Build) {
  & pwsh -NoProfile -File tools\ninja_locked.ps1 @targets
  if ($LASTEXITCODE -ne 0) { throw "build failed ($LASTEXITCODE)" }
}

$ctest = 'C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\ctest.exe'
if (-not (Test-Path $ctest)) { $ctest = 'ctest' }
$pattern = '^(' + ($targets -join '|') + ')$'
& $ctest --test-dir build-ui -R $pattern --output-on-failure
exit $LASTEXITCODE
