# Does a change reach the real songs?
#
# Every synthesis test in this project uses a SYNTHETIC sequence, so they prove the machinery and say
# nothing about the wiring. Two rounds ended with code that compiled, passed a synthetic check, and did
# nothing at all in practice - 0xA4 lost a cue to a missing switch (docs/11 11.17), 0xDD had its cue
# filtered out (docs/11 11.15.2). A synthetic test cannot see either. This can, in ten seconds, and it
# produces a LIST OF SONGS rather than a yes.
#
# Usage:
#     pwsh tools/impact_sweep.ps1 control            # sweep twice: MUST report 0 differences
#     pwsh tools/impact_sweep.ps1 save    before     # sweep now, keep the result
#     ... make a change, rebuild ...
#     pwsh tools/impact_sweep.ps1 compare before     # which songs' audio actually changed
#
# The control is not optional decoration. Without it a difference could be nondeterminism and the whole
# comparison would be worthless, so run it once against a build you have not changed.
#
# Render speed is around 120x realtime, so a full 90-song pass at 8 s each takes about five seconds.

[CmdletBinding()]
param(
  [Parameter(Mandatory = $true, Position = 0)]
  [ValidateSet('control', 'save', 'compare', 'list')]
  [string]$Action,

  [Parameter(Position = 1)]
  [string]$Name = 'baseline',

  [int]$Seconds = 8,
  [string]$FixtureDir = 'FF7PSF',
  [string]$Exe = 'build\tools\psfinfo.exe'
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$store = Join-Path $root 'scratch\impact'
$temp = Join-Path $store 'probe.wav'
New-Item -ItemType Directory -Force -Path $store | Out-Null

if (-not (Test-Path (Join-Path $root $Exe))) {
  Write-Host "error: no such executable: $Exe  (build it first)"; exit 1
}
$songs = @(Get-ChildItem (Join-Path $root $FixtureDir) -Filter '*.minipsf' -ErrorAction SilentlyContinue |
           Sort-Object Name)
if ($songs.Count -eq 0) {
  Write-Host "error: no .minipsf fixtures in $FixtureDir"; exit 1
}

# Write-Host for every message and ONE value on the pipeline. Write-Output inside a function goes into
# the pipeline, which is how a sweep once returned an array of message+hashtable and reported a count of
# 2 instead of 90 (docs/11 11.24.1). That trap has now cost two rounds; it is designed out here.
function Get-SweepHashes([string]$label) {
  $map = [ordered]@{}
  $watch = [System.Diagnostics.Stopwatch]::StartNew()
  foreach ($song in $songs) {
    & (Join-Path $root $Exe) --render $song.FullName $temp $Seconds noloop *> $null
    if (Test-Path $temp) {
      $map[$song.Name] = (Get-FileHash $temp -Algorithm MD5).Hash
      Remove-Item $temp -Force
    }
  }
  $watch.Stop()
  Write-Host ("  {0}: {1} of {2} rendered in {3} s" -f $label, $map.Count, $songs.Count,
              [math]::Round($watch.Elapsed.TotalSeconds, 1))
  return $map
}

function Compare-Sweeps($before, $after, [string]$beforeLabel, [string]$afterLabel) {
  $changed = @()
  foreach ($song in $before.Keys) {
    if (-not $after.Contains($song)) { continue }
    if ($before[$song] -ne $after[$song]) { $changed += $song }
  }
  Write-Host ""
  Write-Host ("  {0} -> {1}: {2} of {3} song(s) changed" -f $beforeLabel, $afterLabel,
              $changed.Count, $before.Count)
  if ($changed.Count -gt 0 -and $changed.Count -le 40) {
    $changed | Sort-Object | ForEach-Object { Write-Host "    $_" }
  } elseif ($changed.Count -gt 40) {
    Write-Host "    (too many to list)"
  }
  return $changed.Count
}

switch ($Action) {
  'control' {
    Write-Host "control: sweeping the SAME build twice. This must report 0 differences."
    $a = Get-SweepHashes 'run A'
    $b = Get-SweepHashes 'run B'
    $diff = Compare-Sweeps $a $b 'run A' 'run B'
    if ($diff -ne 0) {
      Write-Host ""
      Write-Host "  *** THE RENDER IS NOT DETERMINISTIC - comparisons against it mean nothing ***"
      exit 1
    }
    Write-Host ""
    Write-Host "  deterministic: comparisons against this build are meaningful"
  }
  'save' {
    $map = Get-SweepHashes $Name
    $map | Export-Clixml (Join-Path $store "$Name.xml")
    Write-Host ("  saved: {0}" -f (Join-Path $store "$Name.xml"))
  }
  'compare' {
    $file = Join-Path $store "$Name.xml"
    if (-not (Test-Path $file)) { Write-Host "error: no saved sweep called '$Name' - run save first"; exit 1 }
    $before = Import-Clixml $file
    $after = Get-SweepHashes 'now'
    [void](Compare-Sweeps $before $after $Name 'now')
  }
  'list' {
    Get-ChildItem $store -Filter '*.xml' -ErrorAction SilentlyContinue |
      ForEach-Object { Write-Host ("  {0}" -f $_.BaseName) }
  }
}
