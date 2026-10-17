# akseq_mcp_probe.ps1 — run the out-of-process acceptance checks for the in-app MCP seam (docs/47).
#
# WHY A WRAPPER AND WHAT IT IS FOR. `ctest` runs `gate_mcp_transport`, which drives the seam IN PROCESS and
# therefore cannot test the socket, the HTTP framing or the readiness line. This runs the other half:
# `tools/akseq_mcp_probe.py` starts the REAL application with `--mcp-port`, waits for the readiness line, and
# talks to it through a real client over a real port. Between them the transport is covered.
#
#     pwsh -NoProfile -File tools/akseq_mcp_probe.ps1
#     pwsh -NoProfile -File tools/akseq_mcp_probe.ps1 -BuildDir build-mcp -SkipAgreement
#
# POWERSELL, NOT A .CMD. AGENTS.md §7: a `.cmd` needs a human to double-click it, so an agent that shells out
# to one stalls. Exit code 0 = every check passed, 1 = a check failed, 2 = the probe could not run at all
# (no executable, no fixture, no Python) — the three are kept apart so a broken harness is not mistaken for a
# broken feature.
#
# THE BINARY IT DRIVES IS THE ONE THE USER RUNS, by default: `build-ui\ui\akseq-qt.exe`, the canonical tree
# `run-cetra.cmd` launches. `-BuildDir` exists for a verification tree, and the default is stated rather than
# implied because AGENTS.md §5 records a whole round lost to verifying the wrong binary.
param(
  [string]$BuildDir = 'build-ui',
  [string]$Song = 'FF7PSF/101 The Prelude.minipsf',
  [string]$Exe = '',
  [string]$Python = '',
  [switch]$SkipInert,
  [switch]$SkipAgreement
)

$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot

if ($Exe -eq '') {
  $Exe = Join-Path $repo "$BuildDir\ui\akseq-qt.exe"
}
$probe = Join-Path $repo 'tools\akseq_mcp_probe.py'

if (-not (Test-Path $Exe)) {
  Write-Host "FAIL: no application at $Exe" -ForegroundColor Red
  Write-Host "      pass -BuildDir, or build the tree first. The default is build-ui (the canonical tree)." -ForegroundColor Red
  exit 2
}
if (-not (Test-Path $probe)) {
  Write-Host "FAIL: the probe is missing at $probe" -ForegroundColor Red
  exit 2
}
if (-not (Test-Path (Join-Path $repo $Song))) {
  Write-Host "FAIL: no fixture at $Song (fixtures are user-supplied and never committed)" -ForegroundColor Red
  exit 2
}

# THE PYTHON INTERPRETER. Looked for in the order the repository already uses: the argument, then
# `python`/`python3` on PATH. A missing interpreter is exit 2 — the harness could not run — rather than a
# failed check, because "the probe did not run" and "the seam is broken" are different answers.
if ($Python -ne '') {
  $interpreter = $Python
} else {
  $interpreter = $null
  foreach ($candidate in 'python', 'python3', 'py') {
    $found = Get-Command $candidate -ErrorAction SilentlyContinue
    if ($found) { $interpreter = $found.Source; break }
  }
}
if (-not $interpreter) {
  Write-Host 'FAIL: no Python interpreter found (pass -Python <path>)' -ForegroundColor Red
  exit 2
}

# Qt's runtime DLLs must be findable by the application this starts. Resolve the kit the same way the rest
# of the tooling does ($QTDIR first, then the two installer spellings), instead of naming one kit that does
# not exist on this machine (audit 04 S-11).
$qtBin = $null
$qtCandidates = @('C:\Qt\6.12.0\win64_msvc2022_64\bin', 'C:\Qt\6.12.0\msvc2022_64\bin')
if ($env:QTDIR) { $qtCandidates = @((Join-Path $env:QTDIR 'bin')) + $qtCandidates }
foreach ($candidate in $qtCandidates) {
  if (Test-Path $candidate) { $qtBin = $candidate; break }
}
if ($qtBin) { $env:Path = "$qtBin;$env:Path" }

# A RUNNING APPLICATION WOULD HOLD THE LINK AND, WORSE, COULD BE THE ONE THE PROBE TALKS TO. Never killed —
# AGENTS.md §7: a kill from a second process is indistinguishable from a crash.
$running = @(Get-Process akseq-qt -ErrorAction SilentlyContinue)
if ($running.Count -gt 0) {
  Write-Host "FAIL: an akseq-qt (pid $($running[0].Id)) is already running." -ForegroundColor Red
  Write-Host '      Not killing it: close it and re-run. A kill would be reported as the app dying.' -ForegroundColor Red
  exit 2
}

$arguments = @($probe, '--exe', $Exe, '--song', $Song)
if ($SkipInert) { $arguments += '--skip-inert' }
if ($SkipAgreement) { $arguments += '--skip-agreement' }

Write-Host "akseq-mcp probe" -ForegroundColor Cyan
Write-Host "  application: $Exe"
Write-Host "  fixture:     $Song"
Write-Host "  interpreter: $interpreter"
Write-Host ''

& $interpreter @arguments
$code = $LASTEXITCODE

Write-Host ''
if ($code -eq 0) {
  Write-Host 'akseq-mcp probe: PASS' -ForegroundColor Green
} else {
  Write-Host "akseq-mcp probe: FAIL (exit $code)" -ForegroundColor Red
}
exit $code
