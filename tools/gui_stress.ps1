# Stress the running application the way the smoke does, but in a LOOP and with the pane geometry
# churned - because the failure the lead is seeing moves between steps, which is what a memory bug
# looks like and what a fixed test sequence cannot pin down.
#
# Run it against the AddressSanitizer build and read the ASan report from stderr: the first invalid
# write aborts the process and names its own file and line.
#
#   pwsh tools/gui_stress.ps1 -Exe build-asan\app\akseq.exe -Minutes 4
param(
  [string]$Exe = 'build-asan\app\akseq.exe',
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
Get-Process akseq -ErrorAction SilentlyContinue | Stop-Process -Force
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
    8 { [void][Stress]::Click($h, [int]($w * 0.55), $hh - 12); Note 'rack strip click' }
    9 { [void][Stress]::Click($h, [int]($w - 120), $hh - 12); Note 'reverb badge click' }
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
if (-not $died) { Get-Process akseq -ErrorAction SilentlyContinue | Stop-Process -Force }
Write-Output "stress: $ops operations, died=$died"
Write-Output "stress: last operations: $($log -join ' | ')"
Write-Host '--- stderr tail:'
Get-Content $errPath -ErrorAction SilentlyContinue | Select-Object -Last 40
if ($died) { exit 1 } else { exit 0 }
