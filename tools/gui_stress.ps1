# Stress the running application the way the smoke does, but in a LOOP and with the pane geometry
# churned - because the failure the lead is seeing moves between steps, which is what a memory bug
# looks like and what a fixed test sequence cannot pin down.
#
# Run it against the AddressSanitizer build and read the ASan report from stderr: the first invalid
# write aborts the process and names its own file and line.
#
#   pwsh tools/gui_stress.ps1 -Exe build-ui\ui\akseq-qt.exe -Minutes 4
#
# FOR THE ADDRESS-SANITIZER USE THIS WAS WRITTEN FOR, point -Exe at an ASan build of the Qt shell. The old
# default here was build-asan\app\akseq.exe — the retired Win32 shell, which is no longer built by default
# (docs/archive/17-qt-migration-plan.md phase Q7), so that path no longer resolves to anything.
param(
  [string]$Exe = 'build-ui\ui\akseq-qt.exe',
  [int]$Minutes = 4,
  [int]$Seed = 12345,
  [string]$ErrLog = 'scratch\stress.err'
)
$ErrorActionPreference = 'Stop'
Add-Type @"
using System; using System.Runtime.InteropServices;
public class Stress {
  [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
  [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int cmd);
  [DllImport("user32.dll")] public static extern bool MoveWindow(IntPtr h, int x, int y, int w, int hh, bool repaint);
  public static void Click(IntPtr h, int x, int y) {
    IntPtr lp = (IntPtr)((y << 16) | (x & 0xFFFF));
    PostMessage(h, 0x0201, (IntPtr)1, lp); System.Threading.Thread.Sleep(40);
    PostMessage(h, 0x0202, (IntPtr)0, lp); System.Threading.Thread.Sleep(40);
  }
  public static void Drag(IntPtr h, int x0, int y0, int x1, int y1) {
    PostMessage(h, 0x0201, (IntPtr)1, (IntPtr)((y0 << 16) | (x0 & 0xFFFF))); System.Threading.Thread.Sleep(40);
    PostMessage(h, 0x0200, (IntPtr)1, (IntPtr)((y1 << 16) | (x1 & 0xFFFF))); System.Threading.Thread.Sleep(40);
    PostMessage(h, 0x0202, (IntPtr)0, (IntPtr)((y1 << 16) | (x1 & 0xFFFF))); System.Threading.Thread.Sleep(40);
  }
  public static void Key(IntPtr h, int vk) {
    PostMessage(h, 0x0100, (IntPtr)vk, (IntPtr)0); System.Threading.Thread.Sleep(30);
    PostMessage(h, 0x0101, (IntPtr)vk, (IntPtr)0); System.Threading.Thread.Sleep(30);
  }
  public static void Wheel(IntPtr h, int x, int y, int delta) {
    PostMessage(h, 0x020A, (IntPtr)((delta << 16) & 0xFFFF0000), (IntPtr)((y << 16) | (x & 0xFFFF)));
  }
  public struct RECT { public int L, T, Rt, B; }
}
"@

$root = Split-Path -Parent $PSScriptRoot
Set-Location $root
# REFUSE TO RUN ALONGSIDE ANOTHER INSTANCE, do not kill one. This used to `Stop-Process -Force` any
# akseq it found, which means this script and any other driver of the same single-instance application
# end each other's runs - and the victim reports a death it did not have, on whichever step it was on.
# That is exactly the "the failing step moves between runs" signature this project spent three rounds
# calling memory corruption.
$alive = @(Get-Process akseq-qt -ErrorAction SilentlyContinue)
if ($alive.Count -gt 0) {
  Write-Output "stress: FAIL - akseq is already running (pid $($alive[0].Id)); refusing to start a second"
  Write-Output "        driver. A kill from here would be indistinguishable from the application dying."
  exit 2
}
Start-Sleep -Milliseconds 400
$errPath = Join-Path $root $ErrLog
Remove-Item $errPath -ErrorAction SilentlyContinue
$proc = Start-Process -FilePath (Join-Path $root $Exe) -ArgumentList "`"$root\FF7PSF`"" `
  -RedirectStandardOutput (Join-Path $root 'scratch\stress.out') -RedirectStandardError $errPath -PassThru
for ($i = 0; $i -lt 40 -and $proc.MainWindowHandle -eq 0; $i++) { Start-Sleep -Milliseconds 250; $proc.Refresh() }
$h = $proc.MainWindowHandle
if ($h -eq 0) { Write-Output 'stress: FAIL - no window'; exit 1 }
Write-Output "stress: driving $Exe (pid $($proc.Id))"

$rand = [System.Random]::new($Seed)
$deadline = (Get-Date).AddMinutes($Minutes)
$ops = 0
$log = New-Object System.Collections.ArrayList
function Note([string]$what) { [void]$log.Add($what); if ($log.Count -gt 14) { $log.RemoveAt(0) } }

while ((Get-Date) -lt $deadline) {
  $proc.Refresh()
  if ($proc.HasExited) { break }
  $r = New-Object Stress+RECT
  [void][Stress]::GetClientRect($h, [ref]$r)
  $w = $r.Rt; $hh = $r.B
  if ($w -le 0 -or $hh -le 0) { Start-Sleep -Milliseconds 200; continue }

  switch ($rand.Next(0, 16)) {
    0 { [void][Stress]::Click($h, 100, 70);  Note 'tab sequencer' }             # two-pane view
    1 { [void][Stress]::Click($h, 100, 46);  Note 'tab instruments' }           # ADSR + waveform
    2 { [void][Stress]::Click($h, 100, 20);  Note 'tab songs' }
    3 { [void][Stress]::Click($h, [int]($w * 0.6), [int]($hh * 0.7)); Note 'click notation' }
    4 { [void][Stress]::Key($h, 0x2D); Note 'Insert' }                          # note insert (length-changing)
    5 { [void][Stress]::Key($h, 0x2E); Note 'Delete' }
    6 { [void][Stress]::Key($h, 0x25); [void][Stress]::Key($h, 0x27); Note 'arrows' }
    7 { [void][Stress]::Drag($h, 700, [int]($hh * 0.45), 700, [int]($hh * 0.3)); Note 'divider drag' }
    # THE BOTTOM BAND, NOT THE TRANSPORT BUTTONS. These two used `$hh - 12`, which is the transport
    # button row - and those buttons are laid out right to left from `width - 14`, so `width - 120` is
    # **Export WAV** (its rectangle is width-204..width-112). The stress then spent its whole budget
    # blocked in a full offline render, WER logged the process as `AppHangTransient` - a HANG, not a
    # crash - and the empty sanitizer output was read as "AddressSanitizer found nothing" when in fact
    # ASan had never been exercised at all. The lane/rack strip sits at
    # `height - kTransportHeight - kScrollBarThickness - 2 - kRackStripHeight`, so `$hh - 55` is in it.
    8 { [void][Stress]::Click($h, [int]($w * 0.55), $hh - 55); Note 'rack strip click' }
    9 { [void][Stress]::Click($h, [int]($w - 30), $hh - 55); Note 'reverb badge click' }
    10 { [void][Stress]::Click($h, 380, $hh - 180); Note 'effect lane label click' }
    11 { [void][Stress]::Drag($h, [int]($w * 0.5), $hh - 165, [int]($w * 0.6), $hh - 120); Note 'lane handle drag' }
    12 { [void][Stress]::ShowWindow($h, 3); Start-Sleep -Milliseconds 120; [void][Stress]::ShowWindow($h, 9); Note 'maximize/restore' }
    13 { [void][Stress]::MoveWindow($h, 40, 40, 1700 + $rand.Next(0, 220), 900 + $rand.Next(0, 120), $true); Note 'resize' }
    14 { [void][Stress]::Click($h, 930, 60); Note 'ADSR field click' }
    15 { [void][Stress]::Click($h, 100, 72); [void][Stress]::Key($h, 0x20); Note 'play from sequencer tab' }
  }
  $ops++
  Start-Sleep -Milliseconds 30
}

$proc.Refresh()
$died = $proc.HasExited
# THE EXIT CODE IS THE POINT. "died=True" is the one fact that needs no reporting: whether it was a
# FAULT (0xC0000005, 0xC0000409, 0xC0000374, 0xC00000FD - a real bug) or a KILL (0xFFFFFFFF, which is
# TerminateProcess(h,-1) and means somebody ran Stop-Process) decides whether there is anything to
# investigate at all. Throwing this away is what made the first attempt at this bug stall.
if ($died) {
  $code = $proc.ExitCode
  Write-Output ("stress: exit code 0x{0:X8} ({1})" -f ([uint32]$code), $code)
  if ($code -eq -1) {
    Write-Output "stress: -1 means the process was KILLED, not that it faulted. This run is void."
  } else {
    $ev = Get-WinEvent -FilterHashtable @{LogName='Application'; StartTime=(Get-Date).AddMinutes(-15)} `
          -ErrorAction SilentlyContinue | Where-Object { $_.Message -match 'akseq' } | ForEach-Object {
      if ($_.Message -match 'Fault offset: (\S+)') { $matches[1] }
    } | Select-Object -Last 1
    if ($ev) { Write-Output "stress: fault offset $ev  (resolve: pwsh -File tools\resolve_rva.ps1 -Exe $Exe -Rva $ev)" }
    else { Write-Output "stress: no Application-log fault entry, so it exited rather than faulted" }
  }
} else {
  # AUDIT S-03: kill only the instance this run started. The old line killed EVERY akseq-qt on the machine,
  # which is indistinguishable from a crash in the next run's log and can destroy another session's work.
  if (-not $proc.HasExited) { $proc | Stop-Process -Force }
}
Write-Output "stress: $ops operations, died=$died"
Write-Output "stress: last operations: $($log -join ' | ')"
Write-Host '--- stderr tail:'
Get-Content $errPath -ErrorAction SilentlyContinue | Select-Object -Last 40
if ($died) { exit 1 } else { exit 0 }
