# mesen_launch.ps1 - start the Mesen 2 MCP build HEADLESS with a ROM, wait until its MCP port answers,
# and (optionally) hand back a live handle for querying.
#
# THE USER'S RULE, WHICH THIS FILE EXISTS TO OBEY
#   "I cannot always be around to click Run." ... "Please. Stop. Opening Up. Mesen. With. Mark of the Web."
# Anything that can raise a Windows "Open File - Security Warning" - or any modal at all - stops an
# unattended session until a human clicks it. So this launcher:
#
#   * runs Mesen HEADLESS (`--testRunner`), which starts no window at all (verified: MainWindowHandle 0);
#   * refuses to launch if the binary carries a Mark of the Web (Zone.Identifier);
#   * never downloads, copies or extracts anything;
#   * never kills a process it did not start;
#   * bounds every wait, so it cannot hang.
#
# THE BINARY AND WHY IT IS THE ONLY ONE
#   F:\InfinityTester\SNES Version\mesen-mcp\bin\win-x64\Release\Mesen.exe   (fork 2.1.1, built 2026-07-12)
#   DOTNET_ROOT must be F:\InfinityTester\SNES Version\.dotnet
# F:\InfinityTester is the current, trusted location (the user, 2026-10-19: "Mesen 2 MCP is located in
# F:\InfinityTester"). C:\InfinityTester was the former location and no longer exists on this machine,
# so the defaults below point at F: and nothing else.
# The MCP server is C++ and started unconditionally in Emulator::Initialize, so it comes up in headless
# mode too. Port 127.0.0.1:12345, newline-delimited JSON, one request per connection.
#
# DO NOT launch any other Mesen on this machine for this work:
#   * the portable copy an earlier agent made under scratch\ (it is what produced the SmartScreen prompt)
#   * a fresh download (same reason, guaranteed)
#
# TWO TRAPS, BOTH MEASURED
#   1. The ROM path MUST be quoted. `Start-Process -ArgumentList @($rom)` does NOT quote: it joins with
#      spaces, the path splits, and Mesen silently comes up with rom_loaded:false instead of an error.
#   2. NEVER call the MCP `load_rom` method. It answers ok:true and WEDGES the fork - the console never
#      boots. The ROM goes on the command line, which is what this script does.
#   Also: do NOT add `--novideo`. take_screenshot then returns ok:true and writes nothing.
#
# Usage:
#   pwsh -File tools/mesen_launch.ps1 -Rom "<rom>"                       headless, ready, leaves it running
#   pwsh -File tools/mesen_launch.ps1 -Rom "<rom>" -TimeoutSeconds 600   how long before it is stopped
#
# TWO MEASURED TRAPS IN THIS AREA, both paid for by the FF6 round:
#   * `--timeout=<n>` IS NOT HONOURED by this fork: an instance with `-TimeoutSeconds 900` was still serving
#     MCP at 83,190 emulated frames. This script therefore starts a detached WATCHER that stops the pid it
#     launched (re-checking pid, name and start time first), so the bound in the message is true.
#   * `Mesen.exe --help` STARTS AN EMULATOR with no ROM instead of printing help. Do not run it to inspect
#     the flags; read this file's argument list instead.
#
# VERIFIED 2026-10-13, end to end: launched with `-TimeoutSeconds 90` on the FF5 ROM, it reported
# `MCP READY on 127.0.0.1:12345 pid=62556 visible_windows=0`, and 100 s later that pid was gone with no Mesen
# process left on the machine -- so the bound printed here is kept, not promised.
#
# IF A CAPTURE'S SOCKET REFUSES WHILE THE PORT LOOKS READY, CHECK `-TimeoutSeconds` FIRST: the watcher stops
# the pid at that bound, so a capture that needs 45 s of ROM boot plus a watch window must pass a bound larger
# than the whole window. A listening port is also not the same as an emulator that answers an RPC -- poll
# `get_state` until a real response arrives before starting a watch.
#   pwsh -File tools/mesen_launch.ps1 -Rom "<rom>" -ProbeArgb            also dump ARAM + DSP evidence
#   pwsh -File tools/mesen_launch.ps1 -Rom "<rom>" -Seconds 20 -Shot out.png -Aram out.bin
# Exit codes: 0 ready | 2 bad arguments | 3 binary/runtime missing or blocked | 4 port never answered

[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$Rom,
    # How long this instance is allowed to run. A detached watcher stops pid it launched after this many
    # seconds (see the end of the file): the fork's own `--timeout` is passed but NOT honoured, measured.
    [int]$TimeoutSeconds = 600,
    # How long to wait for the MCP port to answer.
    [int]$ReadySeconds = 40,
    # Optional: let it run this many seconds, then grab a screenshot and an ARAM dump.
    [int]$Seconds = 0,
    [string]$Shot,
    [string]$Aram,
    [string]$MesenExe = 'F:\InfinityTester\SNES Version\mesen-mcp\bin\win-x64\Release\Mesen.exe',
    [string]$DotnetRoot = 'F:\InfinityTester\SNES Version\.dotnet',
    [int]$Port = 12345,
    [switch]$NoAudio
)

$ErrorActionPreference = 'Stop'

function Fail([int]$code, [string]$message) {
    Write-Host "mesen_launch: $message" -ForegroundColor Red
    exit $code
}

function Test-Port([int]$p) {
    $c = [System.Net.Sockets.TcpClient]::new()
    try { $c.Connect('127.0.0.1', $p); return $true }
    catch { return $false }
    finally { $c.Dispose() }
}

# --- preconditions -------------------------------------------------------------------------------
if (-not (Test-Path -LiteralPath $Rom)) { Fail 2 "ROM not found: $Rom" }
if (-not (Test-Path -LiteralPath $MesenExe)) { Fail 3 "Mesen MCP build not found: $MesenExe" }
if (-not (Test-Path -LiteralPath $DotnetRoot)) { Fail 3 "DOTNET_ROOT not found: $DotnetRoot" }

# The Mark-of-the-Web check is not a formality: a file with a Zone.Identifier stream makes Windows ask
# a human to click Run, and an unattended session then stalls forever. Refuse rather than risk it.
$zone = Get-Item -LiteralPath $MesenExe -Stream Zone.Identifier -ErrorAction SilentlyContinue
if ($null -ne $zone) {
    Fail 3 ("$MesenExe carries a Mark of the Web (Zone.Identifier). Launching it would raise a security prompt that needs a human to click Run. Do not unblock a downloaded copy - use the binary above, which is already trusted on this machine.")
}
Write-Host "mesen_launch: MOTW check clean (no Zone.Identifier on the binary)"

# --- port ----------------------------------------------------------------------------------------
# A stale instance holding the port looks exactly like a hang. We do NOT kill it - a kill from a second
# process is indistinguishable from a crash - we report it and let the caller decide.
if (Test-Port $Port) {
    Fail 4 "port $Port is already listening. Something is already running; this script will not kill it. Close it yourself, or use the existing instance."
}

# --- launch headless ------------------------------------------------------------------------------
$env:DOTNET_ROOT = $DotnetRoot
$argList = @('--testRunner')
if ($NoAudio) { $argList += '--noaudio' }
$argList += "--timeout=$TimeoutSeconds"
$argList += ('"{0}"' -f $Rom)   # quoted: Start-Process does not quote for you, and this path has spaces

Write-Host "mesen_launch: headless start"
Write-Host "mesen_launch:   exe  $MesenExe"
Write-Host "mesen_launch:   rom  $Rom"
Write-Host "mesen_launch:   args $($argList -join ' ')"
$proc = Start-Process -FilePath $MesenExe -ArgumentList $argList -PassThru

# --- wait for the port to ACCEPT a connection ------------------------------------------------------
$deadline = (Get-Date).AddSeconds($ReadySeconds)
$ready = $false
while ((Get-Date) -lt $deadline) {
    if ($proc.HasExited) { Fail 4 "Mesen exited during startup with code $($proc.ExitCode)." }
    if (Test-Port $Port) { $ready = $true; break }
    Start-Sleep -Milliseconds 300
}
if (-not $ready) { Fail 4 "MCP port $Port did not answer within $ReadySeconds s (pid $($proc.Id) is still running)." }

# A window would defeat the point. Prove there is none rather than assuming.
$wins = @()
Add-Type -ErrorAction SilentlyContinue -TypeDefinition @'
using System; using System.Runtime.InteropServices; using System.Text;
public class MlaWin {
  public delegate bool EnumProc(IntPtr h, IntPtr l);
  [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc cb, IntPtr l);
  [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
  [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
  public static int VisibleFor(uint want) {
    int n = 0;
    EnumWindows((h, l) => { uint pid; GetWindowThreadProcessId(h, out pid);
      if (pid == want && IsWindowVisible(h)) n++; return true; }, IntPtr.Zero);
    return n;
  }
}
'@
$wins = [MlaWin]::VisibleFor([uint32]$proc.Id)
Write-Host ("mesen_launch: MCP READY on 127.0.0.1:{0}  pid={1}  visible_windows={2}" -f $Port, $proc.Id, $wins) -ForegroundColor Green
if ($wins -ne 0) {
    Write-Host "mesen_launch: WARNING - this instance has $wins visible window(s); it is not headless." -ForegroundColor Yellow
}

# --- optional evidence capture ----------------------------------------------------------------------
if ($Seconds -gt 0 -or $Shot -or $Aram) {
    $wait = if ($Seconds -gt 0) { $Seconds } else { 5 }
    Write-Host "mesen_launch: letting it run $wait s before sampling ..."
    Start-Sleep -Seconds $wait

    $py = @'
import socket, json, sys, os
def rpc(p, timeout=8.0):
    s = socket.socket(); s.settimeout(timeout); s.connect(("127.0.0.1", 12345))
    s.sendall((json.dumps(p) + "\n").encode()); buf = b""
    while b"\n" not in buf:
        c = s.recv(65536)
        if not c: break
        buf += c
    s.close(); return json.loads(buf.decode().strip())
out = {}
st = rpc({"id":1,"method":"get_state"}).get("result", {})
out["state"] = st
aram_path = sys.argv[1] if len(sys.argv) > 1 and sys.argv[1] != "-" else None
shot_path = sys.argv[2] if len(sys.argv) > 2 and sys.argv[2] != "-" else None
shot = rpc({"id":1,"method":"take_screenshot"}, timeout=15)
out["screenshot_ok"] = bool(shot.get("ok"))
if aram_path:
    # memory_type is an INTEGER index: SpcRam = 21. The server clamps size to 256 per request.
    buf = bytearray()
    for base in range(0, 0x10000, 256):
        r = rpc({"id":1,"method":"read_memory","address":base,"size":256,"memory_type":21})
        res = r.get("result", {})
        d = res.get("data") if isinstance(res, dict) else None
        if not d: break
        buf.extend(d)
    open(aram_path, "wb").write(bytes(buf))
    out["aram_bytes"] = len(buf)
    # The DSP register file: 128 bytes, SpcDspRegisters = 23.
    r = rpc({"id":1,"method":"read_memory","address":0,"size":128,"memory_type":23})
    dsp = (r.get("result", {}) or {}).get("data") or []
    out["dsp_mvol"] = dsp[0x0C] if len(dsp) > 0x0C else None
    out["dsp_dir"]  = dsp[0x5D] if len(dsp) > 0x5D else None
    envx = [dsp[v*0x10+8] for v in range(8)] if len(dsp) >= 128 else []
    out["dsp_envx"] = envx
    out["voices_sounding"] = sum(1 for e in envx if e)
print(json.dumps(out))
'@
    $probe = Join-Path $env:TEMP 'mesen_probe_launch.py'
    Set-Content -LiteralPath $probe -Value $py -Encoding UTF8
    $a = if ($Aram) { $Aram } else { '-' }
    $s = if ($Shot) { $Shot } else { '-' }
    $json = & python $probe $a $s 2>&1 | Select-Object -Last 1
    Write-Host "mesen_launch: evidence $json"
}

Write-Host ("MESEN_READY {{""pid"":{0},""port"":{1},""headless"":{2}}}" -f $proc.Id, $Port, ($wins -eq 0))

# --- enforce the bound ourselves, because the fork's --timeout does NOT do it -----------------------
#
# MEASURED (FF6 round, 2026-10-13/14): with `-TimeoutSeconds 900` the instance was still serving MCP at
# 83,190 emulated frames, well past the bound, so the line that used to be printed here ("this instance
# stops itself... nothing to kill") was FALSE and invited an agent to leave an emulator running for the rest
# of a session. The flag stays (harmless, and correct on a build that honours it) and a detached watcher now
# makes the documented contract true.
#
# IT ONLY EVER STOPS THE PROCESS THIS SCRIPT STARTED, and it re-checks the pid, the process NAME and the
# START TIME before doing so, so a recycled pid cannot be hit and a Mesen another agent launched cannot be
# touched. That is the same rule the rest of this repository follows: never kill what you did not start.
$pwshPath = (Get-Process -Id $PID).Path
$startTicks = $proc.StartTime.Ticks
$watcher = "Start-Sleep -Seconds $TimeoutSeconds; " +
           "`$p = Get-Process -Id $($proc.Id) -ErrorAction SilentlyContinue; " +
           "if (`$p -and `$p.ProcessName -eq 'Mesen' -and `$p.StartTime.Ticks -eq $startTicks) { " +
           "Stop-Process -Id $($proc.Id) -Force }"
try {
    Start-Process -FilePath $pwshPath -ArgumentList @('-NoProfile', '-NonInteractive', '-Command', $watcher) `
                  -WindowStyle Hidden | Out-Null
    Write-Host "mesen_launch: a watcher will stop pid $($proc.Id) after $TimeoutSeconds s (Mesen's own --timeout is not honoured by this fork)"
} catch {
    Write-Host "mesen_launch: WARNING - could not start the stop watcher; stop pid $($proc.Id) yourself when done"
}
Write-Host "mesen_launch: manual stop, if you need it earlier: Stop-Process -Id $($proc.Id) -Force"
exit 0
