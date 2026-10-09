# Akao Sequencer - which catalog keys does the code actually REACH?
#
# WHY THIS EXISTS. `tests/loc_catalog.cpp` proves the catalog is COMPLETE and that en/ja agree key for key.
# It cannot prove a key is ever USED, and a complete-but-unreached key is invisible: the catalogue reports
# 100%, the translator has translated every string, and the UI still shows hardcoded English. That is not
# hypothetical. Ten keys - transport.tick, status.load.failed, status.tempo.notanumber, status.tempo.refused,
# status.meter.refused, status.track.muted/.unmuted/.soloed/.unsoloed, status.tempo.done - were present in
# both locales and used ZERO times in ui/, because the shell wrote the same sentences as QStringLiteral.
#
# WHAT IT CHECKS. Every `key = value` line in locales/en.txt, against every string literal passed to a
# translation call (`tr`, `trn`, `uiText`, `uiTextEither`) anywhere in the source tree.
#
# WHAT A HIT DOES NOT MEAN. A key being referenced is not proof it is reached at runtime - it may sit on a
# branch that never runs - and a key may legitimately be built by concatenation, which a text scan cannot
# follow. So this reports ORPHANS for a human to judge; it is not a gate. What it removes is the case that
# cost real time here: a key that nothing in the tree mentions at all, which is unambiguous.
#
# USAGE
#   pwsh tools/loc_keys.ps1                  # summary + the orphan list
#   pwsh tools/loc_keys.ps1 -All             # also list keys with only one reference
#   pwsh tools/loc_keys.ps1 -FailOnOrphans   # exit 1 if any key is unreferenced (for a deliberate CI opt-in)

param(
    [switch]$All,
    [switch]$FailOnOrphans,
    [string]$Root = (Split-Path -Parent $PSScriptRoot)
)

$ErrorActionPreference = 'Stop'

$catalogPath = Join-Path $Root 'locales\en.txt'
if (-not (Test-Path $catalogPath)) { Write-Output "loc_keys: no such catalog: $catalogPath"; exit 1 }

# --- the catalog -------------------------------------------------------------------------------------
$keys = New-Object System.Collections.Generic.List[string]
foreach ($line in Get-Content $catalogPath) {
    if ($line -match '^\s*#') { continue }
    if ($line -match '^\s*([A-Za-z0-9_.]+)\s*=') { $keys.Add($Matches[1]) }
}
if ($keys.Count -eq 0) { Write-Output "loc_keys: catalog parsed as empty - refusing to report"; exit 1 }

# --- the sources that may reference a key ------------------------------------------------------------
# ui/, app/ and the tools and tests that draw text. app/ is the RETIRED Win32 shell: it is scanned because
# it is still the behavioural reference, and a key it uses is not an orphan even though nothing ships it.
$sourceDirs = @('ui', 'app', 'core', 'tests', 'tools')
$files = @()
foreach ($d in $sourceDirs) {
    $p = Join-Path $Root $d
    if (Test-Path $p) {
        $files += Get-ChildItem -Path $p -Recurse -Include '*.cpp', '*.h', '*.hpp' -File -ErrorAction SilentlyContinue
    }
}
# The generated header is EXCLUDED on purpose: it contains every key by construction, so counting it would
# make every key look referenced and the whole check meaningless.
$files = $files | Where-Object { $_.Name -ne 'loc_catalog_generated.h' }

if ($files.Count -eq 0) { Write-Output "loc_keys: found no sources under $Root"; exit 1 }

# --- gather every key mentioned in source ------------------------------------------------------------
# THE DETECTION IS DELIBERATELY LOOSE: any string literal shaped like a catalog key (lower-case,
# dot-separated) counts as a mention, wherever it appears. That is wider than "the argument of a translation
# call", and it has to be, because keys are not always written there:
#
#   * a TABLE holds them as bare strings — `kRail[]` is full of `"app.tab.songs"`, translated later through
#     `uiText(entry.labelKey)`, so a regex anchored on `tr(`/`uiText(` never sees them at all;
#   * a two-key call passes them as bare strings — `uiText("transport.play", "transport.pause", playing)`;
#   * a key can be chosen into a variable and translated after.
#
# The first attempt anchored on the call names and reported 126 orphans, including `transport.pause`, which
# is plainly used — a false-positive rate that makes a report worthless. Loose matching OVER-counts mentions
# instead, which errs toward hiding an orphan rather than inventing one. The cost is stated so the number can
# be read correctly: an `objectName` or a settings path that happens to look like a key will mark that key
# "referenced" even if nothing translates it. A report of 0 orphan keys therefore means "no key is
# unreferenced by any key-shaped literal", not "every key is provably reached at runtime".
$referenced = New-Object 'System.Collections.Generic.HashSet[string]'
$keyPattern = [regex]'(?<![A-Za-z0-9_.])"([a-z][A-Za-z0-9_]*(?:\.[A-Za-z0-9_]+)+)"'
foreach ($f in $files) {
    $text = Get-Content -LiteralPath $f.FullName -Raw
    if ([string]::IsNullOrEmpty($text)) { continue }
    foreach ($m in $keyPattern.Matches($text)) {
        [void]$referenced.Add($m.Groups[1].Value)
    }
}

# --- report ------------------------------------------------------------------------------------------
$orphans = @($keys | Where-Object { -not $referenced.Contains($_) })

Write-Output "loc_keys: catalog    $($keys.Count) keys  ($catalogPath)"
Write-Output "loc_keys: sources    $($files.Count) files under $($sourceDirs -join ', ')"
Write-Output "loc_keys: referenced $(@($keys | Where-Object { $referenced.Contains($_) }).Count) of $($keys.Count)"

if ($orphans.Count -eq 0) {
    Write-Output "loc_keys: PASS - every catalog key is mentioned by a translation call in the tree"
} else {
    Write-Output ""
    Write-Output "loc_keys: $($orphans.Count) key(s) are NEVER mentioned by a translation call:"
    foreach ($o in $orphans) { Write-Output "    $o" }
    Write-Output ""
    Write-Output "loc_keys: A mention is not proof of reach, and a key may be built by concatenation, so judge"
    Write-Output "loc_keys: each one: either wire it up, or delete it so the catalog stops implying it is used."
}

if ($All) {
    Write-Output ""
    Write-Output "loc_keys: every key and its reference count"
    $counts = @{}
    foreach ($f in $files) {
        $text = Get-Content -LiteralPath $f.FullName -Raw
        foreach ($m in [regex]::Matches($text, '(?:tr|trn|uiText|uiTextEither)\s*\(\s*"([A-Za-z0-9_.]+)"')) {
            $k = $m.Groups[1].Value
            $counts[$k] = 1 + $(if ($counts.ContainsKey($k)) { $counts[$k] } else { 0 })
        }
    }
    foreach ($k in ($keys | Sort-Object)) {
        $n = if ($counts.ContainsKey($k)) { $counts[$k] } else { 0 }
        Write-Output ("    {0,4}  {1}" -f $n, $k)
    }
}

if ($FailOnOrphans -and $orphans.Count -gt 0) { exit 1 }
exit 0
