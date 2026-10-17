# ff5_measure_batch.ps1 -- build, play and capture every synthetic FF5 song a measurement section asks for.
#
# WHY POWERSHELL OWNS THE EMULATOR. A Mesen launched from Python with `subprocess.Popen` exits shortly after
# the launcher reports MCP READY -- the launcher's stdout pipe closes when Python stops reading it, and the
# emulator goes with it, so the capture dies with "the MCP connection closed" or never sees the port at all.
# Launched from a PowerShell job it stays up (measured: port answering at 3.0 s and still answering 30 s
# later). So the orchestration lives here and the Python side only captures and analyses.
#
# WHY IT WAITS FOR THE PORT TO CLOSE BETWEEN RUNS. A stale emulator still holding port 12345 made every run
# measure the PREVIOUS song: "delay operand 0" reported the counter armed to 1, and the tempo-150 run reported
# the tempo operand as 250. Both numbers were plausible; both belonged to the wrong song.
#
# USAGE
#   python tools/ff5/diagnostics/ff5_measure.py --section all --mode emit --out runs.json
#   pwsh -File tools/ff5/diagnostics/ff5_measure_batch.ps1 -Runs runs.json -Synth scratch\lead\synth.exe
#   python tools/ff5/diagnostics/ff5_measure.py --section all --mode analyse --out results.json
#
# -Only takes a name or a prefix, so one song can be re-measured without replaying the section.
param(
  [Parameter(Mandatory = $true)][string]$Runs,
  [Parameter(Mandatory = $true)][string]$Synth,
  [string]$HostSong = "FF5SNES/107 The Battle.spc",
  [string]$OutDir = "scratch\lead",
  [string]$Only = ""
)

$ErrorActionPreference = "Stop"
$repo = Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $PSScriptRoot))
Set-Location $repo
$port = 12345

function Test-Port {
  try {
    $client = New-Object Net.Sockets.TcpClient('127.0.0.1', $port)
    $client.Close()
    return $true
  } catch { return $false }
}

function Stop-Emulator {
  Get-Process Mesen -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
  for ($i = 0; $i -lt 60; $i++) {
    if (-not (Test-Port)) { Start-Sleep -Milliseconds 300; return }
    Start-Sleep -Milliseconds 250
  }
  throw "port $port still answers after killing Mesen; refusing to measure the wrong song"
}

$songs = Get-Content -LiteralPath $Runs -Raw | ConvertFrom-Json
if ($Only -ne "") { $songs = $songs | Where-Object { $_.name -like "$Only*" } }
"$($songs.Count) song(s) to measure"

$failed = @()
foreach ($song in $songs) {
  $name = $song.name
  $spc = Join-Path $OutDir "sn_$name.spc"
  $capture = Join-Path $OutDir "cap_$name.json"
  try {
    Stop-Emulator

    # build the song, and keep the tool's decode proof for the record
    $build = & $Synth --spc $HostSong --stream $song.stream --out $spc --tracks $song.tracks 2>&1
    if ($LASTEXITCODE -ne 0) {
      throw "ff5_synth_song refused it: $($build | Select-Object -Last 3 | Out-String)"
    }

    # one emulated second costs 12/11.24 wall seconds; give the launcher a margin and a hard watcher stop
    $timeout = [int]($song.seconds * 12 / 11.24) + 60
    $job = Start-Job -ScriptBlock {
      param($root, $file, $seconds)
      Set-Location $root
      pwsh -File tools/mesen_launch.ps1 -Rom $file -TimeoutSeconds $seconds 2>&1
    } -ArgumentList $repo, $spc, $timeout

    $ready = $false
    for ($i = 0; $i -lt 180; $i++) {
      if (Test-Port) { $ready = $true; break }
      Start-Sleep -Milliseconds 250
    }
    if (-not $ready) { throw "the MCP port never answered for $spc" }

    $args = @("tools/ff5/diagnostics/ff5_probe.py", "--seconds", "$($song.seconds)", "--out", $capture,
              "--aram", "0x3C:16", "--aram", "0x0100:2", "--aram", "0x0120:2", "--aram", "0x0140:2",
              "--aram", "0x0160:2", "--aram", "0x7C:2")
    $output = & python @args 2>&1
    if ($LASTEXITCODE -ne 0) { throw "capture failed: $($output | Select-Object -Last 3 | Out-String)" }
    $rate = ($output | Select-String -Pattern 'samples over' | Select-Object -First 1).ToString().Trim()
    "  $name : $rate"

    Remove-Job $job -Force -ErrorAction SilentlyContinue
    Stop-Emulator
  } catch {
    $failed += $name
    "  $name : FAILED -- $_"
    Remove-Job $job -Force -ErrorAction SilentlyContinue
    Stop-Emulator
  }
}

Stop-Emulator
if ($failed.Count -gt 0) {
  "FAILED: $($failed -join ', ')"
  exit 1
}
"all $($songs.Count) song(s) captured"
