# Akao Sequencer -- drive the running application through every path a user has.
#
# WHY THIS EXISTS
#
# The twenty gates cover the core. None of them executes the APPLICATION, so every bug that lives in
# app/main.cpp -- wrong per-song state, an out-of-bounds index, a control wired to the wrong thing --
# is invisible to them. Two examples, both found by hand:
#
#   * mute and solo leaked onto the next song, so a channel was silently missing from every song
#     opened after one mute;
#   * transpose after a delete read events[-1]. Release read garbage and carried on; a DEBUG build
#     asserted and died. That is what this script would have caught.
#
# So it runs the DEBUG build, because that is the one with iterator checking, and reports the step it
# died on. A Release run of the same sequence proves nothing.
#
# USAGE
#   pwsh -File tools/smoke_app.ps1 [path\to\akseq.exe]
#
# Default exe is build-verify-debug/app/akseq.exe. Exits 0 if the application survived every step,
# 1 otherwise, and prints the stderr so an assertion is visible rather than merely fatal.

param(
  [string]$Exe = "build-verify-debug\app\akseq.exe",
  [string]$Fixtures = "FF7PSF"
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$exePath = Join-Path $root $Exe
$fixturePath = Join-Path $root $Fixtures

if (-not (Test-Path $exePath)) { Write-Output "smoke: no such executable: $exePath"; exit 1 }
if (-not (Test-Path $fixturePath)) { Write-Output "smoke: no fixtures at $fixturePath"; exit 1 }

# A fresh settings file, so the application starts on a known song rather than whatever the last run
# left behind. Without this the note-click coordinates below mean different things on every run.
Remove-Item (Join-Path $env:APPDATA "AkaoSequencer\settings.txt") -Force -ErrorAction SilentlyContinue
Get-Process akseq -ErrorAction SilentlyContinue | Stop-Process -Force
Start-Sleep -Milliseconds 400

$tmp = Join-Path $env:TEMP "akseq-smoke"
New-Item -ItemType Directory -Force -Path $tmp | Out-Null
$errLog = Join-Path $tmp "stderr.txt"
Remove-Item $errLog -Force -ErrorAction SilentlyContinue

Start-Process -FilePath $exePath -ArgumentList "`"$fixturePath`"" -WorkingDirectory $root `
  -RedirectStandardOutput (Join-Path $tmp "stdout.txt") -RedirectStandardError $errLog
Start-Sleep -Seconds 6

Add-Type @"
using System; using System.Text; using System.Runtime.InteropServices;
public class Smoke {
  public delegate bool Proc(IntPtr h, IntPtr l);
  [DllImport("user32.dll")] public static extern bool EnumWindows(Proc p, IntPtr l);
  [DllImport("user32.dll")] public static extern bool EnumChildWindows(IntPtr parent, Proc p, IntPtr l);
  [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetClassName(IntPtr h, StringBuilder s, int n);
  [DllImport("user32.dll")] public static extern IntPtr SendMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
  [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
  public static IntPtr Main(uint want) { IntPtr f=IntPtr.Zero;
    EnumWindows((h,l)=>{ uint pid; GetWindowThreadProcessId(h,out pid);
      if(pid==want){ var c=new StringBuilder(256); GetClassName(h,c,256);
        if(c.ToString()=="AkaoSequencerWindow"){ f=h; return false; } } return true; }, IntPtr.Zero);
    return f; }
  public static IntPtr List(uint want) { IntPtr f=IntPtr.Zero;
    EnumWindows((h,l)=>{ uint pid; GetWindowThreadProcessId(h,out pid);
      if(pid==want){ EnumChildWindows(h,(c,m)=>{ var s=new StringBuilder(256);
          GetClassName(c,s,256); if(s.ToString()=="ListBox"){ f=c; return false; } return true; }, IntPtr.Zero);
        if(f!=IntPtr.Zero) return false; } return true; }, IntPtr.Zero);
    return f; }
  public static void Click(IntPtr h, int x, int y) {
    IntPtr lp = (IntPtr)((y << 16) | (x & 0xFFFF));
    PostMessage(h, 0x0201, (IntPtr)1, lp); PostMessage(h, 0x0202, (IntPtr)0, lp); }
  public static void Key(IntPtr h, int vk) {
    PostMessage(h, 0x0100, (IntPtr)vk, (IntPtr)0); PostMessage(h, 0x0101, (IntPtr)vk, (IntPtr)0); }
}
"@

$proc = Get-Process akseq -ErrorAction SilentlyContinue | Select-Object -First 1
if (-not $proc) {
  Write-Output "smoke: the application did not start"
  Get-Content $errLog -ErrorAction SilentlyContinue | Select-Object -First 10
  exit 1
}
$h = [Smoke]::Main([uint32]$proc.Id)
$list = [Smoke]::List([uint32]$proc.Id)
Write-Output "smoke: driving $Exe (pid $($proc.Id))"

# Each step is a thing a user can do. Order matters: a note is selected before the edit keys, and the
# out-of-bounds case is reached by transposing AFTER a delete, which is the whole point of that pair.
$steps = @(
  @{ n = "click a note";         f = { [Smoke]::Click($h, 874, 717) } },
  @{ n = "Insert";               f = { [Smoke]::Key($h, 0x2D) } },
  @{ n = "Delete";               f = { [Smoke]::Key($h, 0x2E) } },
  @{ n = "transpose ]";          f = { [Smoke]::Key($h, 0xDD) } },
  @{ n = "transpose [ no note";  f = { [Smoke]::Key($h, 0xDB) } },
  @{ n = "mute M";               f = { [Smoke]::Key($h, 0x4D) } },
  @{ n = "solo S";               f = { [Smoke]::Key($h, 0x53) } },
  @{ n = "modulation F4";        f = { [Smoke]::Key($h, 0x73) } },
  @{ n = "help F1";              f = { [Smoke]::Key($h, 0x70) } },
  @{ n = "dismiss F1";           f = { [Smoke]::Key($h, 0x70) } },
  @{ n = "language F2";          f = { [Smoke]::Key($h, 0x71) } },
  @{ n = "code page F3";         f = { [Smoke]::Key($h, 0x72) } },
  @{ n = "snap N";               f = { [Smoke]::Key($h, 0x4E) } },
  @{ n = "loop L";               f = { [Smoke]::Key($h, 0x4C) } },
  @{ n = "play Space";           f = { [Smoke]::Key($h, 0x20) } },
  @{ n = "mixer volume click";   f = { [Smoke]::Click($h, 380, 202) } },
  @{ n = "mixer pan click";      f = { [Smoke]::Click($h, 495, 202) } },
  @{ n = "notation zoom in";     f = { [Smoke]::Click($h, 1406, 396) } },
  @{ n = "arrangement zoom out"; f = { [Smoke]::Click($h, 1886, 99) } },
  @{ n = "select track row 6";   f = { [Smoke]::Click($h, 420, 270) } },
  @{ n = "switch song";          f = { [void][Smoke]::SendMessage($list, 0x0186, [IntPtr]7, [IntPtr]0); [void][Smoke]::PostMessage($h, 0x0111, [IntPtr](1 -bor (1 -shl 16)), $list) } },
  @{ n = "another song";         f = { [void][Smoke]::SendMessage($list, 0x0186, [IntPtr]20, [IntPtr]0); [void][Smoke]::PostMessage($h, 0x0111, [IntPtr](1 -bor (1 -shl 16)), $list) } },
  @{ n = "stop Space";           f = { [Smoke]::Key($h, 0x20) } },
  @{ n = "Home";                 f = { [Smoke]::Key($h, 0x24) } },
  @{ n = "arrow keys";           f = { [Smoke]::Key($h, 0x25); [Smoke]::Key($h, 0x26); [Smoke]::Key($h, 0x27); [Smoke]::Key($h, 0x28) } },
  @{ n = "PageDown";             f = { [Smoke]::Key($h, 0x22) } }
)

$died = $null
foreach ($step in $steps) {
  & $step.f
  Start-Sleep -Milliseconds 450
  $proc.Refresh()
  if ($proc.HasExited) { $died = $step.n; break }
}

Get-Process akseq -ErrorAction SilentlyContinue | Stop-Process -Force

if ($died) {
  Write-Output "smoke: FAIL -- the application died on '$died'"
  Write-Output "smoke: stderr follows"
  Get-Content $errLog -ErrorAction SilentlyContinue | Select-Object -First 20
  exit 1
}

# stderr is checked even on a clean exit: an assert that the debug CRT routes to a dialog rather than
# an abort would otherwise pass silently.
$noise = Get-Content $errLog -ErrorAction SilentlyContinue |
  Where-Object { $_ -match 'assert|Assertion|invalid parameter|out of range|Expression:' }
if ($noise) {
  Write-Output "smoke: FAIL -- the application survived but reported a fault"
  $noise | Select-Object -First 20
  exit 1
}

Write-Output "smoke: PASS -- survived all $($steps.Count) steps with a clean stderr"
exit 0
