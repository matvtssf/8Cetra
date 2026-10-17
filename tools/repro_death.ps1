# Reproduce the GUI death deterministically and REPORT WHAT KIND OF DEATH IT WAS.
#
# Three distinct outcomes are possible and the previous attempt could not tell them apart:
#
#   CRASH  - the process exits with an SEH code: 0xC0000005 access violation, 0xC0000409 fast-fail/GS
#            stack cookie, 0xC0000374 heap corruption, 0xC00000FD stack overflow, 0xC000041D fatal
#            user-callback exception (a fault inside a WndProc/timer/audio callback).
#   HANG   - the process is ALIVE but no longer pumping messages. Detected here with
#            SendMessageTimeout(SMTO_ABORTIFHUNG), not guessed at. A hang is not a crash and the fix
#            will be in a different place.
#   KILLED - exited with 0xFFFFFFFF (-1). That is TerminateProcess(h, -1), i.e. somebody ran
#            `Stop-Process -Force` on it - smoke_app.ps1 and verify_both.ps1 both do exactly that at
#            their start. A -1 is NOT evidence of a bug in the application; it means the run was
#            stepped on and must be repeated.
#
#   pwsh -File tools/repro_death.ps1 -Exe build-ui\ui\akseq-qt.exe -Runs 3 -Seconds 60
#
# NOTE: this reproducer was written for the retired Win32 shell's crash signatures (drawApp/loadSong
# offsets, WndProc user-callback exceptions). The crash CLASSIFICATION below is generic and still useful
# for any Windows GUI binary; the RVA hints and the resolve_rva example are Win32-shell-era and no longer
# name live code. See docs/archive/17-qt-migration-plan.md phase Q7.
param(
  [string]$Exe = 'build-ui\ui\akseq-qt.exe',
  [int]$Runs = 3,
  [int]$Seconds = 60,
  [int]$Seed = 12345,
  [switch]$Quiet
)
$ErrorActionPreference = 'Stop'
Add-Type @"
using System; using System.Runtime.InteropServices;
public class Repro {
  [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
  [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int cmd);
  [DllImport("user32.dll")] public static extern bool MoveWindow(IntPtr h, int x, int y, int w, int hh, bool repaint);
  [DllImport("user32.dll", SetLastError=true)]
  public static extern IntPtr SendMessageTimeout(IntPtr h, uint m, IntPtr w, IntPtr l, uint flags, uint ms, out IntPtr res);
  // SMTO_ABORTIFHUNG = 0x0002. Returns 0 if the window did not answer within `ms`.
  public static bool Responsive(IntPtr h, uint ms) {
    IntPtr r;
    IntPtr ok = SendMessageTimeout(h, 0x0000, IntPtr.Zero, IntPtr.Zero, 0x0002, ms, out r);
    return ok != IntPtr.Zero;
  }
  public static void Click(IntPtr h, int x, int y) {
    IntPtr lp = (IntPtr)((y << 16) | (x & 0xFFFF));
    PostMessage(h, 0x0201, (IntPtr)1, lp); System.Threading.Thread.Sleep(35);
    PostMessage(h, 0x0202, (IntPtr)0, lp); System.Threading.Thread.Sleep(35);
  }
  public static void Drag(IntPtr h, int x0, int y0, int x1, int y1) {
    PostMessage(h, 0x0201, (IntPtr)1, (IntPtr)((y0 << 16) | (x0 & 0xFFFF))); System.Threading.Thread.Sleep(35);
    PostMessage(h, 0x0200, (IntPtr)1, (IntPtr)((y1 << 16) | (x1 & 0xFFFF))); System.Threading.Thread.Sleep(35);
    PostMessage(h, 0x0202, (IntPtr)0, (IntPtr)((y1 << 16) | (x1 & 0xFFFF))); System.Threading.Thread.Sleep(35);
  }
  public static void Key(IntPtr h, int vk) {
    PostMessage(h, 0x0100, (IntPtr)vk, (IntPtr)0); System.Threading.Thread.Sleep(25);
    PostMessage(h, 0x0101, (IntPtr)vk, (IntPtr)0); System.Threading.Thread.Sleep(25);
  }
  public struct RECT { public int L, T, Rt, B; }
}
"@

$root = Split-Path -Parent $PSScriptRoot
Set-Location $root
New-Item -ItemType Directory -Force -Path scratch | Out-Null
$exeFull = Join-Path $root $Exe
if (-not (Test-Path $exeFull)) { Write-Output "repro: FAIL - no binary at $exeFull"; exit 2 }
Write-Output ("repro: {0}   (exe built {1:yyyy-MM-dd HH:mm:ss})" -f $Exe, (Get-Item $exeFull).LastWriteTime)

function Get-NewestAkseqEvent([int]$pidWanted, [datetime]$since) {
  Get-WinEvent -FilterHashtable @{LogName='Application'; StartTime=$since} -ErrorAction SilentlyContinue |
    Where-Object { $_.Message -match 'akseq' } |
    ForEach-Object {
      $m = $_.Message
      $p = if ($m -match 'Faulting process id: 0x([0-9A-Fa-f]+)') { [Convert]::ToInt32($matches[1],16) } else { 0 }
      [pscustomobject]@{
        Time = $_.TimeCreated; Pid = $p
        Event = if ($m -match 'Event Name: (\S+)') { $matches[1] } else { 'APPCRASH' }
        Exception = if ($m -match 'Exception code: (\S+)') { $matches[1] } else { '-' }
        Offset = if ($m -match 'Fault offset: (\S+)') { $matches[1] } else { '-' }
        Module = if ($m -match 'Faulting module name: (\S+?),') { $matches[1] } else { '-' }
      }
    } | Where-Object { $_.Pid -eq $pidWanted } | Sort-Object Time
}

$deaths = @(); $hangs = @(); $kills = @(); $survived = 0
for ($run = 1; $run -le $Runs; ++$run) {
  # AUDIT 04 S-10: this used to kill EVERY akseq-qt before each run. A second session's app is
  # indistinguishable from a leftover, and killing it manufactures a fake "killed" measurement. The loop
  # stops only the process it started (`$procId`).
  Start-Sleep -Milliseconds 500
  $outPath = Join-Path $root 'scratch\repro.out'
  $errPath = Join-Path $root 'scratch\repro.err'
  Remove-Item $outPath, $errPath -ErrorAction SilentlyContinue
  $startedAt = Get-Date
  $proc = Start-Process -FilePath $exeFull -ArgumentList "`"$root\FF7PSF`"" `
    -RedirectStandardOutput $outPath -RedirectStandardError $errPath -PassThru
  $procId = $proc.Id
  $h = [IntPtr]::Zero
  for ($i = 0; $i -lt 40 -and $h -eq [IntPtr]::Zero; $i++) {
    Start-Sleep -Milliseconds 250; $proc.Refresh()
    if ($proc.HasExited) { break }
    $h = $proc.MainWindowHandle
  }
  if ($h -eq [IntPtr]::Zero) {
    Write-Output "repro: run $run - NO WINDOW (pid $procId, exited=$($proc.HasExited))"
    continue
  }

  $rand = [System.Random]::new($Seed + $run)
  $deadline = (Get-Date).AddSeconds($Seconds)
  $ops = 0
  $log = New-Object System.Collections.ArrayList
  function Note([string]$what) { [void]$log.Add($what); if ($log.Count -gt 12) { $log.RemoveAt(0) } }
  $hung = $false

  while ((Get-Date) -lt $deadline) {
    $proc.Refresh()
    if ($proc.HasExited) { break }
    # A HANG IS DETECTED, NOT INFERRED. If the window will not answer WM_NULL within 2 s it has
    # stopped pumping messages, and that is a different bug from a crash.
    if (-not [Repro]::Responsive($h, 2000)) {
      $hung = $true
      Write-Output ("repro: run {0} HUNG after {1} ops (pid {2})" -f $run, $ops, $procId)
      Write-Output ("repro:   last ops: {0}" -f ($log -join ' | '))
      break
    }
    $r = New-Object Repro+RECT
    [void][Repro]::GetClientRect($h, [ref]$r)
    $w = $r.Rt; $hh = $r.B
    if ($w -le 0 -or $hh -le 0) { Start-Sleep -Milliseconds 100; continue }
    switch ($rand.Next(0, 16)) {
      0  { [void][Repro]::Click($h, 100, 70);  Note 'tab sequencer' }
      1  { [void][Repro]::Click($h, 100, 46);  Note 'tab instruments' }
      2  { [void][Repro]::Click($h, 100, 20);  Note 'tab songs' }
      3  { [void][Repro]::Click($h, [int]($w * 0.6), [int]($hh * 0.7)); Note 'click notation' }
      4  { [void][Repro]::Key($h, 0x2D); Note 'Insert' }
      5  { [void][Repro]::Key($h, 0x2E); Note 'Delete' }
      6  { [void][Repro]::Key($h, 0x25); [void][Repro]::Key($h, 0x27); Note 'arrows' }
      7  { [void][Repro]::Drag($h, 700, [int]($hh * 0.45), 700, [int]($hh * 0.3)); Note 'divider drag' }
      8  { [void][Repro]::Click($h, [int]($w * 0.55), $hh - 12); Note 'rack strip click' }
      9  { [void][Repro]::Click($h, [int]($w - 120), $hh - 12); Note 'reverb badge click' }
      10 { [void][Repro]::Click($h, 380, $hh - 180); Note 'effect lane label click' }
      11 { [void][Repro]::Drag($h, [int]($w * 0.5), $hh - 165, [int]($w * 0.6), $hh - 120); Note 'lane handle drag' }
      12 { [void][Repro]::ShowWindow($h, 3); Start-Sleep -Milliseconds 120; [void][Repro]::ShowWindow($h, 9); Note 'maximize/restore' }
      13 { [void][Repro]::MoveWindow($h, 40, 40, 1700 + $rand.Next(0, 220), 900 + $rand.Next(0, 120), $true); Note 'resize' }
      14 { [void][Repro]::Click($h, 930, 60); Note 'ADSR field click' }
      15 { [void][Repro]::Click($h, 100, 72); [void][Repro]::Key($h, 0x20); Note 'play' }
    }
    $ops++
    Start-Sleep -Milliseconds 20
  }

  Start-Sleep -Milliseconds 400
  $proc.Refresh()
  if ($hung -and -not $proc.HasExited) {
    $hangs += "run $run after $ops ops"
    Get-Process -Id $procId -ErrorAction SilentlyContinue | Stop-Process -Force
  } elseif ($proc.HasExited) {
    $code = $proc.ExitCode
    $hex = ('0x{0:X8}' -f ([uint32]$code))
    $ev = Get-NewestAkseqEvent $procId $startedAt
    $desc = if ($ev) { ($ev | ForEach-Object { "$($_.Event) $($_.Exception) @ $($_.Offset)" }) -join '; ' } else { 'no WER event' }
    if ($code -eq -1) {
      $kills += "run $run after $ops ops"
      Write-Output ("repro: run {0} KILLED (exit -1 / 0xFFFFFFFF) after {1} ops - somebody ran Stop-Process" -f $run, $ops)
    } else {
      $deaths += "run $run after $ops ops ($hex $desc)"
      Write-Output ("repro: run {0} CRASHED after {1} ops - exit {2} - WER: {3}" -f $run, $ops, $hex, $desc)
    }
    Write-Output ("repro:   last ops: {0}" -f ($log -join ' | '))
    $err = Get-Content $errPath -ErrorAction SilentlyContinue
    if ($err) { Write-Output 'repro:   stderr:'; $err | Select-Object -Last 40 | ForEach-Object { "repro:     $_" } }
  } else {
    $survived++
    Write-Output ("repro: run {0} SURVIVED {1} ops in {2}s" -f $run, $ops, $Seconds)
    Get-Process -Id $procId -ErrorAction SilentlyContinue | Stop-Process -Force
  }
}
Write-Output ("repro: SUMMARY crashed={0} hung={1} killed={2} survived={3}" -f $deaths.Count, $hangs.Count, $kills.Count, $survived)
if ($deaths.Count -gt 0) { exit 1 } elseif ($hangs.Count -gt 0) { exit 3 } elseif ($kills.Count -gt 0) { exit 4 } else { exit 0 }
