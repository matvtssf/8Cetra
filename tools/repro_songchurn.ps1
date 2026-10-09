# A TARGETED reproducer for the GUI death: it churns the SONG LIST.
#
# Why song churn. The five real APPCRASH events (exception 0xc0000005, and one 0xc000041d =
# STATUS_FATAL_USER_CALLBACK_EXCEPTION) resolved to three different functions in one binary:
#
#   drawApp   +0x17c0   the status-line lambda at the songs tab
#   loadSong  +0x1a9    the CRT free path at the top of loadSong
#   loadOrigins +0x159  g_app.folder.string() -> defaultPathFor -> path::parent_path
#
# All three run when the user picks a different song in the list. The smoke does that in its
# "switch song" / "another song" steps, which sit immediately before the steps it dies on
# ("arrow keys", "Insert (length)"). repro_death.ps1 never switched songs, which is why it only ever
# found the WAV export button (a slow render, not a crash).
#
# It also AVOIDS the transport buttons: a click at (width-120, height-12) lands on Export WAV and
# blocks for the length of a full render, which reads exactly like a hang and is not one.
#
#   pwsh -File tools/repro_songchurn.ps1 -Exe build-ui\ui\akseq-qt.exe -Runs 10 -Seconds 45
#
# NOTE: the three fault addresses quoted below are from the RETIRED Win32 shell's binary (drawApp,
# loadSong, loadOrigins) and no longer name live code. The churn METHOD — walk the song list repeatedly
# with fresh loads — is still the right reproducer for a per-song state bug, whichever shell runs it.
param(
  [string]$Exe = 'build-ui\ui\akseq-qt.exe',
  [int]$Runs = 10,
  [int]$Seconds = 45,
  [int]$Seed = 4242
)
$ErrorActionPreference = 'Stop'
Add-Type @"
using System; using System.Runtime.InteropServices;
public class Churn {
  [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
  [DllImport("user32.dll")] public static extern IntPtr SendMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
  [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern IntPtr FindWindowEx(IntPtr p, IntPtr after, string cls, string title);
  [DllImport("user32.dll")]
  public static extern IntPtr SendMessageTimeout(IntPtr h, uint m, IntPtr w, IntPtr l, uint flags, uint ms, out IntPtr res);
  public static bool Responsive(IntPtr h, uint ms) {
    IntPtr r; return SendMessageTimeout(h, 0x0000, IntPtr.Zero, IntPtr.Zero, 0x0002, ms, out r) != IntPtr.Zero;
  }
  public static void Click(IntPtr h, int x, int y) {
    IntPtr lp = (IntPtr)((y << 16) | (x & 0xFFFF));
    PostMessage(h, 0x0201, (IntPtr)1, lp); System.Threading.Thread.Sleep(30);
    PostMessage(h, 0x0202, (IntPtr)0, lp); System.Threading.Thread.Sleep(30);
  }
  public static void Key(IntPtr h, int vk) {
    PostMessage(h, 0x0100, (IntPtr)vk, (IntPtr)0); System.Threading.Thread.Sleep(25);
    PostMessage(h, 0x0101, (IntPtr)vk, (IntPtr)0); System.Threading.Thread.Sleep(25);
  }
  public static void Drag(IntPtr h, int x0, int y0, int x1, int y1) {
    PostMessage(h, 0x0201, (IntPtr)1, (IntPtr)((y0 << 16) | (x0 & 0xFFFF))); System.Threading.Thread.Sleep(30);
    PostMessage(h, 0x0200, (IntPtr)1, (IntPtr)((y1 << 16) | (x1 & 0xFFFF))); System.Threading.Thread.Sleep(30);
    PostMessage(h, 0x0202, (IntPtr)0, (IntPtr)((y1 << 16) | (x1 & 0xFFFF))); System.Threading.Thread.Sleep(30);
  }
  // LB_SETCURSEL then LBN_SELCHANGE, exactly as smoke_app.ps1 switches songs.
  public static void PickSong(IntPtr hwnd, IntPtr list, int index) {
    SendMessage(list, 0x0186, (IntPtr)index, IntPtr.Zero);
    PostMessage(hwnd, 0x0111, (IntPtr)(1 | (1 << 16)), list);
    System.Threading.Thread.Sleep(120);
  }
  public static int ListCount(IntPtr list) { return (int)SendMessage(list, 0x018B, IntPtr.Zero, IntPtr.Zero); }
  public struct RECT { public int L, T, Rt, B; }
}
"@

$root = Split-Path -Parent $PSScriptRoot
Set-Location $root
New-Item -ItemType Directory -Force -Path scratch | Out-Null
$exeFull = Join-Path $root $Exe
if (-not (Test-Path $exeFull)) { Write-Output "churn: no binary at $exeFull"; exit 2 }
Write-Output ("churn: {0}   (built {1:yyyy-MM-dd HH:mm:ss})" -f $Exe, (Get-Item $exeFull).LastWriteTime)

$crashes = @(); $hangRuns = 0; $killed = 0; $survived = 0
for ($run = 1; $run -le $Runs; ++$run) {
  Get-Process akseq-qt -ErrorAction SilentlyContinue | Stop-Process -Force
  Start-Sleep -Milliseconds 400
  $outPath = Join-Path $root 'scratch\churn.out'; $errPath = Join-Path $root 'scratch\churn.err'
  Remove-Item $outPath, $errPath -ErrorAction SilentlyContinue
  $startedAt = Get-Date
  $proc = Start-Process -FilePath $exeFull -ArgumentList "`"$root\FF7PSF`"" `
    -RedirectStandardOutput $outPath -RedirectStandardError $errPath -PassThru
  $procId = $proc.Id
  $h = [IntPtr]::Zero
  for ($i = 0; $i -lt 40 -and $h -eq [IntPtr]::Zero; $i++) {
    Start-Sleep -Milliseconds 250; $proc.Refresh(); if ($proc.HasExited) { break }; $h = $proc.MainWindowHandle
  }
  if ($h -eq [IntPtr]::Zero) { Write-Output "churn: run $run - no window"; continue }
  $list = [Churn]::FindWindowEx($h, [IntPtr]::Zero, 'ListBox', $null)
  $songs = if ($list -ne [IntPtr]::Zero) { [Churn]::ListCount($list) } else { 0 }
  if ($run -eq 1) { Write-Output ("churn: list handle {0}, {1} songs" -f $list, $songs) }
  if ($songs -lt 3) { Write-Output "churn: run $run - list has $songs songs, cannot churn"; Get-Process -Id $procId -ErrorAction SilentlyContinue | Stop-Process -Force; continue }

  $rand = [System.Random]::new($Seed + $run)
  $deadline = (Get-Date).AddSeconds($Seconds)
  $ops = 0
  $log = New-Object System.Collections.ArrayList
  function Note([string]$w) { [void]$log.Add($w); if ($log.Count -gt 14) { $log.RemoveAt(0) } }
  $dead = $false

  while ((Get-Date) -lt $deadline) {
    $proc.Refresh(); if ($proc.HasExited) { $dead = $true; break }
    $r = New-Object Churn+RECT; [void][Churn]::GetClientRect($h, [ref]$r)
    $w = $r.Rt; $hh = $r.B
    if ($w -le 0 -or $hh -le 0) { Start-Sleep -Milliseconds 100; continue }
    # y = hh-55 is the lane/rack strip band; y = hh-12 would be Export WAV (a slow render, not a crash).
    switch ($rand.Next(0, 14)) {
      0  { [Churn]::PickSong($h, $list, $rand.Next(0, $songs)); Note 'switch song' }
      1  { [Churn]::PickSong($h, $list, ($songs - 1)); Note 'switch to last song' }
      2  { [Churn]::PickSong($h, $list, 0); Note 'switch to first song' }
      3  { [Churn]::Click($h, 874, 717); Note 'click a note' }
      4  { [Churn]::Key($h, 0x2D); Note 'Insert' }
      5  { [Churn]::Key($h, 0x2E); Note 'Delete' }
      6  { [Churn]::Key($h, 0x24); [Churn]::Key($h, 0x25); [Churn]::Key($h, 0x27); [Churn]::Key($h, 0x22); Note 'Home arrows PageDown' }
      7  { [Churn]::Click($h, 100, 70); Note 'tab sequencer' }
      8  { [Churn]::Click($h, 100, 46); Note 'tab instruments' }
      9  { [Churn]::Click($h, [int]($w * 0.6), [int]($hh * 0.7)); Note 'click notation' }
      10 { [Churn]::Drag($h, 700, [int]($hh * 0.45), 700, [int]($hh * 0.3)); Note 'divider drag' }
      11 { [Churn]::Click($h, [int]($w * 0.55), $hh - 55); Note 'rack strip click' }
      12 { [Churn]::Click($h, [int]($w - 30), $hh - 55); Note 'reverb badge click' }
      13 { [Churn]::Click($h, 380, $hh - 180); Note 'effect lane label click' }
    }
    $ops++
    Start-Sleep -Milliseconds 15
  }

  Start-Sleep -Milliseconds 300
  $proc.Refresh()
  if ($proc.HasExited) {
    $code = $proc.ExitCode
    $hex = ('0x{0:X8}' -f ([uint32]$code))
    $ev = Get-WinEvent -FilterHashtable @{LogName='Application'; StartTime=$startedAt} -ErrorAction SilentlyContinue |
      Where-Object { $_.Message -match 'akseq' } | ForEach-Object {
        $m = $_.Message
        $p = if ($m -match 'Faulting process id: 0x([0-9A-Fa-f]+)') { [Convert]::ToInt32($matches[1],16) } else { -1 }
        [pscustomobject]@{ Pid=$p; Event = if ($m -match 'Event Name: (\S+)') { $matches[1] } else { 'APPCRASH' }
                           Exc = if ($m -match 'Exception code: (\S+)') { $matches[1] } else { '-' }
                           Off = if ($m -match 'Fault offset: (\S+)') { $matches[1] } else { '-' } }
      } | Where-Object { $_.Pid -eq $procId }
    $desc = if ($ev) { ($ev | ForEach-Object { "$($_.Event) $($_.Exc) @ $($_.Off)" }) -join '; ' } else { 'no WER event' }
    if ($code -eq -1) { $killed++; Write-Output ("churn: run {0} KILLED after {1} ops" -f $run, $ops) }
    else {
      $crashes += "run $run after $ops ops: $hex $desc"
      Write-Output ("churn: run {0} *** CRASHED *** after {1} ops - exit {2} - WER: {3}" -f $run, $ops, $hex, $desc)
    }
    Write-Output ("churn:   last ops: {0}" -f ($log -join ' | '))
    $err = Get-Content $errPath -ErrorAction SilentlyContinue
    # KEEP EVERY RUN'S STDERR. A sanitizer report is long and its HEAD names the error, the size and the
    # stack; printing only the tail shows the shadow-byte legend and nothing else.
    Copy-Item $errPath (Join-Path $root "scratch\churn_run$run.err") -Force -ErrorAction SilentlyContinue
    if ($err) {
      Write-Output 'churn:   stderr HEAD:'
      $err | Select-Object -First 45 | ForEach-Object { "churn:     $_" }
    }
  } else {
    $survived++
    Write-Output ("churn: run {0} survived {1} ops" -f $run, $ops)
    Get-Process -Id $procId -ErrorAction SilentlyContinue | Stop-Process -Force
  }
}
Get-Process akseq-qt -ErrorAction SilentlyContinue | Stop-Process -Force
Write-Output ("churn: SUMMARY crashed={0} killed={1} survived={2}" -f $crashes.Count, $killed, $survived)
$crashes | ForEach-Object { Write-Output "  $_" }
if ($crashes.Count -gt 0) { exit 1 } else { exit 0 }
