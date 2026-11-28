# USF oracle window - launcher (PowerShell; never a .cmd: an agent must be able to run it unattended).
#
# The oracle itself lives under gitignored scratch/ (GPLv2 / Project64-non-commercial third-party code, docs/169)
# and so does its window; this script is the one stable way to open it.
#
#   pwsh -File tools/usf_oracle_gui.ps1
#   pwsh -File tools/usf_oracle_gui.ps1 "goldeneye64\101 Dam.miniusf" "goldeneye64\NUS-NGEE-USA.usflib"
#   pwsh -File tools/usf_oracle_gui.ps1 -Selftest                  # headless, prints PASS/FAIL
#   pwsh -File tools/usf_oracle_gui.ps1 -ExitAfter 4000 -AutoRender # for screenshots / scripted looks
#
# The `.usflib` is optional: when it is omitted the window looks the rip's own `_lib` tag up beside the rip, which
# is where every set in this repository keeps it.
[CmdletBinding()]
param(
  [Parameter(Position = 0)][string]$Rip = "",
  [Parameter(Position = 1)][string]$Library = "",
  [double]$Seconds = 8.0,
  [switch]$Selftest,
  [switch]$AutoRender,
  [int]$ExitAfter = 0
)

$ErrorActionPreference = "Stop"
$repo = Split-Path -Parent $PSScriptRoot
$gui = Join-Path $repo "scratch\n64\oracle\usf_oracle_gui.py"
$oracleDir = Join-Path $repo "scratch\n64\oracle"

if (-not (Test-Path $gui)) {
  throw "the USF oracle window is missing: $gui (docs/169 section 8)"
}
if (-not (Test-Path (Join-Path $oracleDir "build\oracle.exe"))) {
  throw ("the USF oracle harness is not built: expected %s\build\oracle.exe " +
         "(cmake -S . -B build -G Ninja; ninja -C build)") -f $oracleDir
}

# THE DEFAULT RIP: the GoldenEye set the repository already carries, so the window opens on something that
# renders. Dam is the song the reverb and note-length rounds were measured on.
if ([string]::IsNullOrWhiteSpace($Rip)) {
  $candidate = Join-Path $repo "goldeneye64\101 Dam.miniusf"
  if (Test-Path $candidate) {
    $Rip = $candidate
    if ([string]::IsNullOrWhiteSpace($Library)) {
      $Library = Join-Path $repo "goldeneye64\NUS-NGEE-USA.usflib"
    }
  }
}

$arguments = @("-I", $gui)
if (-not [string]::IsNullOrWhiteSpace($Rip)) { $arguments += $Rip }
if (-not [string]::IsNullOrWhiteSpace($Library)) { $arguments += $Library }
$arguments += @("--seconds", "$Seconds")
if ($Selftest) { $arguments += "--selftest" }
if ($AutoRender) { $arguments += "--auto-render" }
if ($ExitAfter -gt 0) { $arguments += @("--exit-after", "$ExitAfter") }

Push-Location $oracleDir
try {
  & python @arguments
  exit $LASTEXITCODE
} finally {
  Pop-Location
}
