# Akao Sequencer — AREA-TARGETED test verification.
#
# WHY THIS EXISTS (the user, 2026-11-16: "I don't know what the purpose of that ctest is... it slows my computer down to a
# crawl"). The full `ctest` suite is 253 separate test programs and takes ~13 minutes of CPU: it is the RELEASE regression
# bar, not an iteration check. During work, run only the tests covering what changed:
#
#   pwsh -File tools/verify_area.ps1 -Area hub
#   pwsh -File tools/verify_area.ps1 -Area snes
#   pwsh -File tools/verify_area.ps1 -Area preview
#   pwsh -File tools/verify_area.ps1 -Area n64
#   pwsh -File tools/verify_area.ps1 -Area nes
#   pwsh -File tools/verify_area.ps1 -Area psx
#   pwsh -File tools/verify_area.ps1 -Area audio
#   pwsh -File tools/verify_area.ps1 -Area all-changed     # derive areas from `git status` paths
#   pwsh -File tools/verify_area.ps1 -List                 # show the mapping, run nothing
#
# Scope: `-BuildDir` must already be built (this script never builds, so it cannot fight a running ninja/other agent).
# The RELEASE bar remains `ctest --test-dir build-ui` and is run only when the user asks or before packaging.

param(
    [ValidateSet('hub', 'snes', 'preview', 'n64', 'nes', 'psx', 'audio', 'core', 'all-changed')]
    [string]$Area = 'all-changed',
    [string]$BuildDir = 'build-ui',
    [switch]$List
)

$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
$build = Join-Path $repo $BuildDir

# Test-name regexes per area. These match the registered CTest names; keep them explicit rather than clever.
$areas = [ordered]@{
    hub     = 'hub|projection|planner|gate_song_info|project_roundtrip|undo|serialize'
    snes    = 'snes|spc|lufia|ff4|ff5|ff6|ct_|chrono|sd2|sd3|smrpg|ninspc|suzuki|source_byte|akao'
    preview = 'songlist|preview|audition|selftest'
    n64     = 'n64'
    nes     = 'nes_|nes$|apu'
    psx     = 'psx|psf|ffx|spu2|sq|sntp'
    audio   = 'sdsp|mixer|engine|reverb|renderer|playback'
    core    = 'unit_known_answers|project_roundtrip|driver_registry|driver_fit|edit_|effect_'
}

function Get-ChangedAreas {
    $changed = & git -C $repo status --porcelain 2>$null | ForEach-Object { $_.Substring(3) }
    $picked = [System.Collections.Generic.List[string]]::new()
    foreach ($path in $changed) {
        $area = $null
        switch -Regex ($path) {
            'core[/\\]src[/\\]hub|docs[/\\]189|project_file|hub' { $area = 'hub'; break }
            'codec[/\\]snes|snes|spc|lufia|akao' { $area = 'snes'; break }
            'ui[/\\]shell|ui[/\\]playback|preview|song_list' { $area = 'preview'; break }
            'codec[/\\]n64|n64' { $area = 'n64'; break }
            'codec[/\\]nes|nes' { $area = 'nes'; break }
            'codec[/\\](psx|ps2|smd)|ffx|spu2|psf' { $area = 'psx'; break }
            'play[/\\]|chip[/\\]' { $area = 'audio'; break }
            default { $area = 'core' }
        }
        if (-not $picked.Contains($area)) { $picked.Add($area) }
    }
    return $picked
}

if ($Area -eq 'all-changed') {
    $selected = Get-ChangedAreas
    if ($selected.Count -eq 0) { $selected = @('core') }
} else {
    $selected = @($Area)
}

$patterns = foreach ($a in $selected) {
    if (-not $areas.Contains($a)) { throw "unknown area '$a'" }
    $areas[$a]
}
$regex = ($patterns | ForEach-Object { "($_)" }) -join '|'

if ($List) {
    Write-Host "areas: $($areas.Keys -join ', ')"
    foreach ($a in $selected) { Write-Host ("  {0,-8} -> {1}" -f $a, $areas[$a]) }
    Write-Host "regex: $regex"
    return
}

if (-not (Test-Path (Join-Path $build 'CTestTestfile.cmake'))) {
    throw "no configured test tree at '$build' (build it first; this script never builds)"
}

$ctest = Get-Command ctest.exe -ErrorAction SilentlyContinue
if ($null -eq $ctest) {
    $ctestPath = 'C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\ctest.exe'
    if (-not (Test-Path $ctestPath)) { throw 'ctest.exe not found; add CMake to PATH' }
} else {
    $ctestPath = $ctest.Source
}

Write-Host "verify_area: areas=$($selected -join ',') regex=$regex"
& $ctestPath --test-dir $build -R $regex --output-on-failure
exit $LASTEXITCODE
