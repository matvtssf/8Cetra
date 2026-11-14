# Akao Sequencer — change-scoped test verification.
#
# WHY THIS EXISTS. The full `ctest` suite is 250+ separate programs and takes ~10-15 minutes of CPU: it is the
# RELEASE regression bar, not an iteration check. The user, 2026-11-14: "there has to be a way to do the ctest
# where it doesn't take literally 15 minutes each time you push a feature". So this script runs only the tests
# covering what CHANGED — including changes that are already committed and about to be pushed, which the old
# `all-changed` mode missed because it read `git status` only.
#
#   pwsh -File tools/verify_area.ps1                        # areas from origin/main..HEAD + the working tree
#   pwsh -File tools/verify_area.ps1 -Base HEAD~3           # areas from an explicit base
#   pwsh -File tools/verify_area.ps1 -Area gc               # one area
#   pwsh -File tools/verify_area.ps1 -Area all-changed      # same as no -Area
#   pwsh -File tools/verify_area.ps1 -List                  # show the mapping, run nothing
#
# The full suite remains the RELEASE bar: run `ctest --test-dir build-ui` only when the user asks or immediately
# before a release/packaging. Never concurrently with a build or another agent's run.
#
# Scope: `-BuildDir` must already be built (this script never builds, so it cannot fight a running ninja or
# another agent). After a header/core change, build the affected test targets first:
#   pwsh -File tools/devbuild.ps1 -Target gate_ui,loc_catalog,gc_codec,driver_registry
# A test binary that was not relinked after a generated-header change is a stale test (loc_catalog has bitten
# twice); `devbuild -Target <test>` is what relinks it.

param(
    [ValidateSet('hub', 'snes', 'preview', 'n64', 'nes', 'psx', 'audio', 'gc', 'core', 'all-changed')]
    [string]$Area = 'all-changed',
    [string]$Base = 'origin/main',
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
    # THE GAMECUBE / WII FAMILY AND THE SURFACES A SHELL CHANGE REACHES: the GC codec and driver contract,
    # the driver catalogue/instrument table, the locale catalog (the About credit and filter strings), the
    # UI gates, and the two cheapest always-cheap invariants. Deliberately small: this is the per-push set.
    gc      = 'gc_codec|gc_driver|driver_registry|instrument_standard|loc_catalog|gate_ui|gate_song_info|gate_mcp_transport|unit_known_answers'
    core    = 'unit_known_answers|project_roundtrip|driver_registry|edit_|effect_'
}

# Path -> areas. A path may select more than one area (a shell/locale change reaches both the preview surfaces
# and the GC picker). Order matters: the first matching rule contributes its areas.
$rules = @(
    @{ Pattern = 'codec[/\\]gc|ui[/\\]shell|ui[/\\]song_list|ui[/\\]main|ui[/\\]command_line|locales[/\\]';
       Areas = @('gc', 'preview') }
    @{ Pattern = 'core[/\\]src[/\\]hub|docs[/\\]189|project_file|hub'; Areas = @('hub') }
    @{ Pattern = 'codec[/\\]snes|snes|spc|lufia|snes|akao'; Areas = @('snes') }
    @{ Pattern = 'ui[/\\]playback|preview|song_list'; Areas = @('preview') }
    @{ Pattern = 'codec[/\\]n64|n64'; Areas = @('n64') }
    @{ Pattern = 'codec[/\\]nes|nes'; Areas = @('nes') }
    @{ Pattern = 'codec[/\\](psx|ps2|smd)|ffx|spu2|psf'; Areas = @('psx') }
    @{ Pattern = 'play[/\\]|chip[/\\]'; Areas = @('audio') }
    @{ Pattern = 'core[/\\]|tools[/\\]|CMakeLists'; Areas = @('core') }
)

function Get-ChangedPaths {
    $paths = [System.Collections.Generic.List[string]]::new()
    $collect = {
        param([string[]]$lines)
        foreach ($line in $lines) {
            if ([string]::IsNullOrWhiteSpace($line)) { continue }
            $paths.Add($line.Trim())
        }
    }
    # Committed work that is not on the base yet: the common per-push case (commit, then verify before push).
    if ($Base -ne 'none') {
        & git -C $repo rev-parse --verify --quiet $Base 2>$null | Out-Null
        if ($LASTEXITCODE -eq 0) {
            $collected = & git -C $repo diff --name-only "$Base...HEAD" 2>$null
            & $collect $collected
        }
    }
    # Work in progress: staged, unstaged and new files.
    $collected = & git -C $repo diff --name-only 2>$null
    & $collect $collected
    $collected = & git -C $repo diff --cached --name-only 2>$null
    & $collect $collected
    # UNTRACKED: only source-shaped paths. The repo root legitimately holds user fixtures (gc/, FF7PSF/,
    # *.it, ...) and those must not select tests; a new source file under core/ui/tests/tools/locales is
    # real input to the decision.
    $collected = & git -C $repo status --porcelain 2>$null | ForEach-Object {
        if (-not $_.StartsWith('??')) { return }
        $candidate = $_.Substring(3)
        if ($candidate -match '[/\\]$') { return }
        if ($candidate -match '^(core|ui|tests|tools|locales)[/\\]' -or
            $candidate -match '^CMakeLists\.txt$' -or
            $candidate -match '^(core|ui|tests|tools|locales)[/\\].*\.(h|hpp|c|cpp|cc|ps1|py|txt)$') {
            $candidate
        }
    }
    & $collect $collected
    # Fixtures, generated directories and docs are never inputs to the test-selection decision.
    return ($paths | Where-Object {
            $_ -and
            ($_ -notmatch '^(scratch|dist|build[^/\\]*)[/\\]') -and
            ($_ -notmatch '^\.') -and
            ($_ -notmatch '^docs[/\\]')
        } | Select-Object -Unique)
}

function Get-ChangedAreas {
    $picked = [System.Collections.Generic.List[string]]::new()
    $changed = Get-ChangedPaths
    foreach ($path in $changed) {
        foreach ($rule in $rules) {
            if ($path -match $rule.Pattern) {
                foreach ($candidate in $rule.Areas) {
                    if (-not $picked.Contains($candidate)) { $picked.Add($candidate) }
                }
                break
            }
        }
    }
    if ($picked.Count -eq 0) { $picked.Add('core') }
    return $picked
}

if ($Area -eq 'all-changed') {
    $selected = Get-ChangedAreas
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
    Write-Host "changed paths vs ${Base}:"
    foreach ($path in Get-ChangedPaths) { Write-Host "  $path" }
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

Write-Host "verify_area: base=$Base areas=$($selected -join ',') regex=$regex"
& $ctestPath --test-dir $build -R $regex --output-on-failure
exit $LASTEXITCODE
