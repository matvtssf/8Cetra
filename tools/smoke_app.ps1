# Akao Sequencer -- drive the running application through every path a user has.
#
# WHY THIS EXISTS
#
# The twenty gates cover the core. None of them executes the APPLICATION, so every bug that lives in
# the shell -- wrong per-song state, an out-of-bounds index, a control wired to the wrong thing --
# is invisible to them. Two examples, both found by hand:
#
#   * mute and solo leaked onto the next song, so a channel was silently missing from every song
#     opened after one mute;
#   * transpose after a delete read events[-1]. Release read garbage and carried on; a DEBUG build
#     asserted and died. That is what this script would have caught.
#
# ⚠ RETARGETED AT THE QT SHELL, NOT YET RE-VALIDATED — READ BEFORE TRUSTING A PASS.
#
# This script was written against the Win32 shell and drives the window with raw Win32 messages
# (PostMessage WM_LBUTTONDOWN/WM_KEYDOWN). The Qt shell is a widget tree with DIFFERENT geometry, so the
# hardcoded click coordinates below were tuned for the old layout and now land on different controls —
# possibly on nothing.
#
# The failure mode that matters: a click on empty space still returns successfully, so this script can
# report "survived every step" while having exercised nothing. That is the exact shape of false pass the
# script's own WHY section was written to prevent.
#
# What IS still trustworthy here: launch, liveness, exit-code classification, and the WER/Application-log
# fault check — none of those depend on coordinates. The STEP COORDINATES need re-deriving against the Qt
# layout, or the interaction steps replacing with Qt-level driving (the shell's own --selftest-edit and
# --selftest-ui cover much of what the clicks were for, and do it without depending on pixel positions).
#
# So it runs the DEBUG build, because that is the one with iterator checking, and reports the step it
# died on. A Release run of the same sequence proves nothing.
#
# USAGE
#   pwsh -File tools/smoke_app.ps1 [path\to\akseq-qt.exe]
#
# Default exe is build-ui/ui/akseq-qt.exe — THE QT SHELL, which replaced the Win32 app/akseq.exe at
# docs/archive/17-qt-migration-plan.md phase Q7. Exits 0 if the application survived every step, 1 otherwise, and
# prints the stderr so an assertion is visible rather than merely fatal.

param(
  [string]$Exe = "build-ui\ui\akseq-qt.exe",
  [string]$Fixtures = "FF7PSF"
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$exePath = Join-Path $root $Exe
$fixturePath = Join-Path $root $Fixtures

# CLEAN UP THE PROCESS THIS RUN STARTED, ON EVERY FAILURE PATH.
#
# A failure that leaves akseq alive MANUFACTURES A SECOND FAILURE: the next run - and verify_both, whose
# guard refuses rather than killing - reports "akseq is already running". One real fault then reads as
# two, and that misreading cost rounds twice in this session ("I thought a teammate was testing").
#
# It is by PID, so it can only ever stop the process THIS run launched, and it is only ever called after
# a failure has been recorded. The start guard is deliberately NOT covered: it exists because killing an
# instance this script did not start was reported as the application dying, which produced three false
# bug reports earlier in the project.
function Stop-SmokeApp {
  if (-not $script:launched) { return }
  $process = Get-Process -Id $script:launched.Id -ErrorAction SilentlyContinue
  if ($process) {
    $process | Stop-Process -Force
    Write-Output "smoke: application closed"
  }
}

# And the same for an UNCAUGHT failure anywhere in the main body: the assertions throw rather than exit
# so their message survives, and without this the process they leave behind is what the next run sees.
trap {
  Write-Output "smoke: FAIL -- $($_.Exception.Message)"
  Stop-SmokeApp
  exit 1
}

if (-not (Test-Path $exePath)) { Write-Output "smoke: no such executable: $exePath"; exit 1 }
if (-not (Test-Path $fixturePath)) { Write-Output "smoke: no fixtures at $fixturePath"; exit 1 }

# THE CAVEAT GOES IN THE OUTPUT, NOT ONLY IN THE HEADER COMMENT.
#
# The header has said "retargeted, not yet re-validated" since the Qt migration, and it is accurate. But a
# comment cannot travel with a result: a log line reading "survived every step", quoted into a report or a
# CI summary, loses the warning that was 30 lines up the file. This banner is printed BEFORE the run, so any
# captured output carries it, and it names the specific failure shape — a click on empty space returns
# successfully, so a pass can mean the steps exercised nothing at all.
Write-Output "smoke: NOTE -- the interaction steps still use Win32 click coordinates tuned for the RETIRED Win32"
Write-Output "smoke:         shell. A PASS here proves launch/liveness/exit/WER behaviour, which does not depend"
Write-Output "smoke:         on coordinates. It does NOT prove the clicks hit their intended controls."
Write-Output "smoke:         The Qt shell's own --selftest-edit / --selftest-ui / --selftest-transport cover the"
Write-Output "smoke:         interaction intent without depending on pixel positions; trust those instead."

# Recorded before anything runs, and compared at the end. See the note there.
$fixtureBefore = @(Get-ChildItem $fixturePath -File | Select-Object -ExpandProperty Name | Sort-Object)

# A fresh settings state, so the application starts on a known song rather than whatever the last run
# left behind. Without this the note-click coordinates below mean different things on every run.
#
# AUDIT 04 S-04: THIS USED TO DELETE THE USER'S SETTINGS FILES OUTRIGHT. They live outside the repository
# (%APPDATA%\Cetra and the legacy %APPDATA%\AkaoSequencer), and deleting them silently reset the user's
# window geometry, last song and zoom after every smoke run. They are now backed up here and restored in a
# `finally` at the end of the script, so the run starts from defaults AND leaves the user's state as it found
# it - including on the early-exit paths below.
$smokeSettings = @()
$smokeBackupDir = Join-Path $root 'scratch\smoke-settings-backup'
Remove-Item $smokeBackupDir -Recurse -Force -ErrorAction SilentlyContinue
foreach ($rel in 'Cetra\settings.txt', 'AkaoSequencer\settings.txt') {
  $settingsPath = Join-Path $env:APPDATA $rel
  $backup = Join-Path $smokeBackupDir ([IO.Path]::GetFileName($env:APPDATA) + '-' + ($rel -replace '[\\]', '-'))
  if (Test-Path $settingsPath) {
    New-Item -ItemType Directory -Force -Path $smokeBackupDir | Out-Null
    Copy-Item -LiteralPath $settingsPath -Destination $backup -Force
    Remove-Item -LiteralPath $settingsPath -Force
    $smokeSettings += @{ Path = $settingsPath; Backup = $backup }
  } else {
    $smokeSettings += @{ Path = $settingsPath; Backup = $null }
  }
}

# REFUSE TO RUN ALONGSIDE ANOTHER INSTANCE. This used to `Stop-Process -Force` any akseq it found,
# which makes this script and any other driver of the same single-instance application kill each
# other. The other run then sees `HasExited` and reports a DEATH IT DID NOT HAVE, on whichever step it
# happened to be on - which is indistinguishable from a memory bug whose victim moves between runs.
# That is not hypothetical: it happened on 2026-10-06 at 07:21-07:23, when a window-title check was run
# against the same exe a stress loop was driving, and it produced exactly the signature this project
# spent three rounds calling memory corruption. So say it and stop, rather than resolving the conflict
# with a kill.
$existing = @(Get-Process akseq-qt -ErrorAction SilentlyContinue)
if ($existing.Count -gt 0) {
  Write-Output "smoke: FAIL - akseq-qt is already running (pid $($existing[0].Id)); refusing to start"
  Write-Output "            a second driver of the same single-instance application. That conflict"
  Write-Output "            would show up below as a death this script caused. Close it, or wait for"
  Write-Output "            the other run to finish, and try again."
  exit 2
}
Start-Sleep -Milliseconds 400

try {

# Run against a COPY of the fixtures, never the real ones. The application writes an exported song
# beside its source - and a WAV export is tens of megabytes - so a mis-aimed click here would litter
# the user's own collection. It did, once: a wrong button coordinate sent "undo" to Export WAV and
# left a 45 MB file in FF7PSF.
#
# The copy lives INSIDE the workspace, not in %TEMP%. Under a confined harness the application cannot
# write to %TEMP% at all - it reports "cannot write <path>" and refuses, correctly - and the export
# check below then fails for a reason that has nothing to do with the application.
$tmp = Join-Path $root "scratch\smoke"
Remove-Item $tmp -Recurse -Force -ErrorAction SilentlyContinue
$songs = Join-Path $tmp "songs"
New-Item -ItemType Directory -Force -Path $songs | Out-Null
Copy-Item (Join-Path $fixturePath "*.psflib") $songs -Force
Get-ChildItem $fixturePath -Filter "*.minipsf" | Select-Object -First 30 | ForEach-Object {
  Copy-Item $_.FullName $songs -Force
# AND THE NAMES. The bank, the songs and the names live in the SAME folder, and the application reads
# names.json from beside the bank - so a copy that takes the .psflib and the .minipsf and leaves
# names.json behind gives the application a bank with no names and marks all 93 articulations
# "(not named yet)".
#
# THAT IS EXACTLY WHAT THE USER SAW, and it is why it could not be reproduced from here: every manual
# launch in this session pointed at the REPOSITORY folder, which has names.json, while every automated
# run pointed at this copy, which did not. The report was right three times and the measuring was
# orthogonal three times - the same lesson as 11.46 and 11.50.2, this time about test CONDITIONS rather
# than test assertions.
foreach ($extra in @('names.json', 'origins.json', 'instruments.json', 'instruments.txt')) {
  $from = Join-Path $fixturePath $extra
  if (Test-Path $from) { Copy-Item $from $songs -Force }
}
}
Write-Output "smoke: using a copy of the fixtures at $songs"

$errLog = Join-Path $tmp "stderr.txt"
Remove-Item $errLog -Force -ErrorAction SilentlyContinue

# -PassThru, so liveness is tested on THE PROCESS WE STARTED. It used to be looked up by name further
# down (`Get-Process akseq-qt | Select -First 1`), which is the process the OS happens to answer first -
# so a second instance, or a leftover from a previous run, could be the one whose `HasExited` this
# script reports.
$launched = Start-Process -FilePath $exePath -ArgumentList "`"$songs`"" -WorkingDirectory $root `
  -RedirectStandardOutput (Join-Path $tmp "stdout.txt") -RedirectStandardError $errLog -PassThru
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
  [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out R r);
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out R r);
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr dc, uint f);
  [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
  [StructLayout(LayoutKind.Sequential)] public struct R { public int L,T,Rt,B; }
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
  // A click ON the song list, which is NOT the same thing as a click on the main window and was the
  // difference between this test passing and the application being broken.
  public static void ClickList(IntPtr list, int x, int y) {
    IntPtr lp = (IntPtr)((y << 16) | (x & 0xFFFF));
    PostMessage(list, 0x0201, (IntPtr)1, lp); PostMessage(list, 0x0202, (IntPtr)0, lp); }
  public static void Key(IntPtr h, int vk) {
    PostMessage(h, 0x0100, (IntPtr)vk, (IntPtr)0); PostMessage(h, 0x0101, (IntPtr)vk, (IntPtr)0); }
  public static void Char(IntPtr h, int ch) {
    PostMessage(h, 0x0102, (IntPtr)ch, (IntPtr)0); }
  public static void Type(IntPtr h, string s) {
    foreach (char c in s) { Char(h, (int)c); } }
  public static void Drag(IntPtr h, int x0, int y0, int x1, int y1) {
    IntPtr d = (IntPtr)((y0 << 16) | (x0 & 0xFFFF));
    PostMessage(h, 0x0201, (IntPtr)1, d);
    IntPtr mid = (IntPtr)((((y0 + y1) / 2) << 16) | (((x0 + x1) / 2) & 0xFFFF));
    PostMessage(h, 0x0200, (IntPtr)1, mid);
    IntPtr up = (IntPtr)((y1 << 16) | (x1 & 0xFFFF));
    PostMessage(h, 0x0200, (IntPtr)1, up);
    PostMessage(h, 0x0202, (IntPtr)0, up); }
}
"@

# WHY THE APPLICATION STOPPED, SAID OUT LOUD.
#
# A death used to be reported as a bare "died on '<step>'", or - worse - as
# `New-Object System.Drawing.Bitmap ... "Parameter is not valid"` thrown by a later hash of a window
# that no longer exists. GetWindowRect on a dead window answers zeros, the bitmap constructor refuses a
# zero-sized image, and the real signal is buried under a symptom of reading it. Windows records the
# exception code and the fault OFFSET inside akseq.exe in the Application log, and that offset resolves
# to a function and a main.cpp line with tools\resolve_rva.ps1. So report that.
#
# The parameter is `$processId`, NOT `$pid`: $PID is a read-only automatic variable and PowerShell
# parameter names are case-insensitive, so `[int]$pid` fails at parse time.
function Report-AkseqDeath([int]$processId, $exitCode) {
  $code = $exitCode
  if ($null -eq $code) {
    try { $code = (Get-Process -Id $processId -ErrorAction Stop).ExitCode } catch { }
  }
  if ($null -ne $code) {
    Write-Output ("smoke: exit code 0x{0:X8} ({1})" -f ([uint32]$code), $code)
    if ($code -eq -1) {
      Write-Output "smoke:   -1 is TerminateProcess(h,-1): SOMEBODY KILLED IT (Stop-Process -Force or"
      Write-Output "smoke:   Task Manager), which is NOT a fault in the application. This run is void."
    }
  }
  $ev = Get-WinEvent -FilterHashtable @{LogName='Application'; StartTime=(Get-Date).AddMinutes(-15)} `
        -ErrorAction SilentlyContinue | Where-Object { $_.Message -match 'akseq' } | ForEach-Object {
    $m = $_.Message
    $p = if ($m -match 'Faulting process id: 0x([0-9A-Fa-f]+)') { [Convert]::ToInt32($matches[1],16) } else { -1 }
    [pscustomobject]@{
      Pid       = $p
      Event     = if ($m -match 'Event Name: (\S+)') { $matches[1] } else { 'APPCRASH' }
      Exception = if ($m -match 'Exception code: (\S+)') { $matches[1] } else { '-' }
      Offset    = if ($m -match 'Fault offset: (\S+)') { $matches[1] } else { '-' }
    }
  } | Where-Object { $_.Pid -eq $processId }
  if ($ev) {
    foreach ($e in $ev) {
      Write-Output ("smoke: WER: {0} exception {1} fault offset {2}" -f $e.Event, $e.Exception, $e.Offset)
      if ($e.Offset -ne '-') {
        # Point the resolver at the SAME binary the smoke ran, so the RVA means something. It used to name
        # build-sym\app\akseq.exe, the retired Win32 shell.
        Write-Output ("smoke:   resolve: pwsh -File tools\resolve_rva.ps1 -Exe {0} -Rva {1}" -f $Exe, $e.Offset)
      }
    }
  } else {
    Write-Output "smoke: no Application-log fault or hang entry for this pid, so it did NOT crash - it"
    Write-Output "smoke:   exited. A real fault leaves an 'Application Error' event naming the offset."
  }
}

$proc = Get-Process -Id $launched.Id -ErrorAction SilentlyContinue
if (-not $proc) {
  Write-Output "smoke: the application did not start"
  Get-Content $errLog -ErrorAction SilentlyContinue | Select-Object -First 10
  # IT MAY STILL BE STARTING. Giving up on it and leaving it to come up later is exactly how a stray
  # akseq outlived a failed run and made the next one refuse to start.
  Stop-SmokeApp
  exit 1
}
$h = [Smoke]::Main([uint32]$proc.Id)
$list = [Smoke]::List([uint32]$proc.Id)
Write-Output "smoke: driving $Exe (pid $($proc.Id))"

# Button centres, derived from the layout rather than read off a screenshot. See the note by the undo
# steps below for why this is spelled out.
#
# The ribbon is at CLIENT y 26..60 (kTitleHeight to kHeaderHeight) and is laid out left to right from
# cursorX = kSidebarWidth + 12 = 280: play (+34+6), stop (+30+6), position readout (+354), then the
# tempo field at 706..802 and the meter at 810..880. A first version of this file used y=78 for both,
# which came from measuring a SCREENSHOT - and PrintWindow draws the window, frame and all, into a
# client-sized bitmap, so image coordinates are not client coordinates. The meter click hit nothing.
$clientRect = New-Object Smoke+R
[void][Smoke]::GetClientRect($h, [ref]$clientRect)
$rowY = [int]($clientRect.B - 17)
$exportRight = [int]$clientRect.Rt - 14
$wavRight = $exportRight - 92 - 6
$exportMidSf2Right = $wavRight - 116 - 6
$importMidRight = $exportMidSf2Right - 92 - 6
$redoRight = $importMidRight - 62 - 6
$undoRight = $redoRight - 62 - 6
$undoX = $undoRight - 31
$redoX = $redoRight - 31
$exportX = $exportRight - 46
$bpmX = 754
$meterX = 845
$ribbonY = 43
# The panes: top = kHeaderHeight, bottom = client height - kTransportHeight, split = top + 42% of it.
$top = 60
$bottom = [int]$clientRect.B - 34
$split = $top + [int](($bottom - $top) * 42 / 100)
$notationRulerY = $split + 6 + 8
$dividerY = $split + 3
Write-Output "smoke: client $($clientRect.Rt)x$($clientRect.B) undo=$undoX redo=$redoX export=$exportX bpm=$bpmX meter=$meterX split=$split"

# Each step is a thing a user can do. Order matters: a note is selected before the edit keys, and the
# out-of-bounds case is reached by transposing AFTER a delete, which is the whole point of that pair.
Add-Type -AssemblyName System.Drawing

# A WINDOW THAT IS GONE IS NOT A BITMAP ERROR.
#
# GetWindowRect on a dead - or not-yet-laid-out - window answers zeros, `New-Object
# System.Drawing.Bitmap(0,0)` then throws "Parameter is not valid", and the real signal, which is that
# the application is not there, is buried under a symptom of trying to read it. That is how a crash came
# to be reported as a drawing error. Check the rectangle first and say which of the two it is.
function Assert-WindowReadable([IntPtr]$win, [string]$what) {
  $r = New-Object Smoke+R
  [void][Smoke]::GetWindowRect($win, [ref]$r)
  if ($r.Rt -le $r.L -or $r.B -le $r.T) {
    $proc.Refresh()
    if ($proc.HasExited) {
      Write-Output "smoke: FAIL -- the application is GONE, so the $what cannot be read."
      Report-AkseqDeath ([int]$proc.Id) $proc.ExitCode
    } else {
      Write-Output "smoke: FAIL -- the window has no rectangle yet, so the $what cannot be read. That is"
      Write-Output "            the window not being laid out, NOT a memory error and NOT a crash."
    }
    Get-Process akseq-qt -ErrorAction SilentlyContinue | Stop-Process -Force
    exit 1
  }
  return $r
}

function TransportHash([IntPtr]$win) {
  # THE CLOCK AND THE TICK COUNTER, not the title.
  #
  # HeaderHash crops (285, 34) and that is the TITLE - which changes when the song changes and never
  # moves during playback. Using it for the transport check reported "the transport never advanced" for a
  # playing song, which is exactly what a crop of the wrong rectangle does: it is stable, and stability
  # in the wrong place reads as nothing happening.
  #
  # The frame offset is DERIVED from the window and client rectangles rather than assumed, because this
  # script has the client size and the assumption has been wrong before.
  $wr = Assert-WindowReadable $win 'transport readout'
  $cr = New-Object Smoke+R
  [void][Smoke]::GetClientRect($win, [ref]$cr)
  $borderX = [int](($wr.Rt - $wr.L - $cr.Rt) / 2)
  $borderY = [int](($wr.B - $wr.T) - $cr.B)
  $bmp = New-Object System.Drawing.Bitmap(($wr.Rt - $wr.L), ($wr.B - $wr.T))
  $g = [System.Drawing.Graphics]::FromImage($bmp)
  $dc = $g.GetHdc()
  [void][Smoke]::PrintWindow($win, $dc, 2)
  $g.ReleaseHdc($dc)
  $g.Dispose()
  # Client (500, 28) 240x28 - the "tick N / total" readout.
  #
  # NOT further left than this: the play and stop BUTTONS sit around x 290..360 and their highlight is
  # part of the control's state, so a crop that includes them changes when the button changes rather than
  # when the transport does - which reported "STOP DID NOT STOP" for a stop that had worked.
  $crop = $bmp.Clone((New-Object System.Drawing.Rectangle((520 + $borderX), (30 + $borderY), 180, 22)), $bmp.PixelFormat)
  $ms = New-Object System.IO.MemoryStream
  $crop.Save($ms, [System.Drawing.Imaging.ImageFormat]::Bmp)
  $bytes = $ms.ToArray()
  $ms.Dispose(); $crop.Dispose(); $bmp.Dispose()
  $sha = [System.Security.Cryptography.SHA256]::Create()
  $hash = [System.BitConverter]::ToString($sha.ComputeHash($bytes)).Replace('-', '')
  $sha.Dispose()
  return $hash.Substring(0, 16)
}

function Wait-TransportStable([IntPtr]$win) {
  # THE CONTROL, and it asks for TWO CONSECUTIVE AGREEMENTS rather than one pair.
  #
  # MEASURED before changing anything: six samples of the idle transport over 2.5 seconds, across five
  # candidate regions of that line, were ALL byte-identical. The clock does NOT tick while the song is
  # paused, because it reads `g_app.playTick` and that does not advance - so the crop is stable once the
  # application has settled, and the intermittent `not stable while idle` (seen with two alternating
  # hashes, one of which the settled window never produces) is a CAPTURE that raced the frame, not a
  # region that changes. Polling for agreement tolerates that race and still FAILS, printing both
  # hashes, if the region really never settles. A check that cannot fail is worse than no check.
  $previous = TransportHash $win
  $lastPair = @($previous, $previous)
  for ($i = 0; $i -lt 8; ++$i) {
    Start-Sleep -Milliseconds 250
    $next = TransportHash $win
    if ($next -eq $previous) {
      return @{ stable = $true; hash = $next; first = $previous; second = $next }
    }
    $lastPair = @($previous, $next)
    $previous = $next
  }
  return @{ stable = $false; hash = $previous; first = $lastPair[0]; second = $lastPair[1] }
}
# --- does STOP actually stop? ----------------------------------------------------------------------
#
# THE REGRESSION THAT REACHED THE USER. Stop was moved out of stopTransport and into the play timer in
# one round; the edits meant to make pause ring out never landed in the next. So stop left the song
# playing for ever, and pause rewound instead of ringing. THE GATE WAS GREEN, THE TESTS PASSED, AND THE
# FEATURE DID NOT EXIST - the only instrument that caught it was the user pressing the button.
#
# The transport readout is its own observable: the clock and the tick counter live in the header, they
# change while the song plays, and STOP MUST RETURN THEM TO WHERE THEY STARTED. No audio device is
# needed and nothing has to be listened to.
#
# It sits HERE, immediately after HeaderHash is defined and while the steps' own application instance is
# still running - the first version of this check was placed after the export block, by which point the
# window handle was stale and the crop threw "Parameter is not valid".
# THE CONTROL FIRST. Two reads while nothing is happening must agree. Without this, a crop of the wrong
# rectangle reports "STOP DID NOT STOP" about a stop that worked - which is exactly what the first version
# of this check did. A check that cannot tell "the crop is unstable" from "the feature is broken" is worse
# than no check at all.
# THE WINDOW MUST BE LAID OUT FIRST. This check sits ABOVE the steps, so it runs soon after the process
# starts - and GetClientRect answers 0x0 until the window has been sized, which makes the crop throw
# "Parameter is not valid" rather than failing a check. Moving the check earlier for a different reason
# introduced this race; waiting for a real client rect removes it.
for ($w = 0; $w -lt 60; ++$w) {
  $ready = New-Object Smoke+R
  [void][Smoke]::GetClientRect($h, [ref]$ready)
  if ($ready.Rt -gt 0 -and $ready.B -gt 0) { break }
  Start-Sleep -Milliseconds 250
}
$ready = New-Object Smoke+R
[void][Smoke]::GetClientRect($h, [ref]$ready)
if ($ready.Rt -le 0 -or $ready.B -le 0) {
  Write-Output "smoke: FAIL -- the window never laid out, so its transport cannot be read"
  Get-Process akseq-qt -ErrorAction SilentlyContinue | Stop-Process -Force
  exit 1
}

$idle = Wait-TransportStable $h
$idleHash = $idle.hash
if (-not $idle.stable) {
  Write-Output "smoke: FAIL -- the transport crop is not stable while idle ($($idle.first) then $($idle.second)), so it"
  Write-Output "            cannot attribute anything to a click. THE CROP IS WRONG, not the application."
  Get-Process akseq-qt -ErrorAction SilentlyContinue | Stop-Process -Force
  exit 1
}

# FALSIFICATION PROBE ($env:SMOKE_FALSIFY=1): the stability control must be able to FAIL.
if ($env:SMOKE_FALSIFY) {
  # FALSIFICATION ($env:SMOKE_FALSIFY=1): prove the control CAN fail, by making the region change
  # between its two samples. This environment cannot be relied on to repaint the readout continuously
  # while the smoke holds the window unfocused (measured: eight samples over two seconds during playback
  # were identical), so the honest falsification SPANS A STATE CHANGE: hash the idle transport, start
  # playback, hash again, and require the same equality the control requires. It must fire.
  $before = TransportHash $h
  [Smoke]::Click($h, 307, $ribbonY)          # play: the readout changes
  Start-Sleep -Milliseconds 2500
  $after = TransportHash $h
  Write-Output "smoke: falsify -- idle $before then starting $after"
  if ($before -eq $after) {
    Write-Output "smoke: FAIL -- the crop did not notice the transport starting, so the stability control cannot fail"
    Get-Process akseq-qt -ErrorAction SilentlyContinue | Stop-Process -Force
    exit 1
  }
  if ($after -ne $idleHash) {
    Write-Output "smoke: falsify -- the STOP comparison would report: STOP DID NOT STOP (playing $after vs idle $idleHash)"
  } else {
    Write-Output "smoke: FAIL -- falsify: the playing hash equals the idle one, so STOP could never fail"
    Get-Process akseq-qt -ErrorAction SilentlyContinue | Stop-Process -Force
    exit 1
  }
  Write-Output "smoke: FALSIFY OK -- the crop changes when the transport moves, and both comparisons fire"
  Get-Process akseq-qt -ErrorAction SilentlyContinue | Stop-Process -Force
  exit 0
}

[Smoke]::Click($h, 307, $ribbonY)          # play
Start-Sleep -Milliseconds 2500
$playingHash = TransportHash $h
[Smoke]::Click($h, 347, $ribbonY)          # stop
# PAST THE RING-OUT. This was 2600 ms for a 1.4 second window; the window is 3.0 seconds now, because
# 1.4 was SHORTER than the ADSR release on these banks and cut the tail - which is what the user heard as
# "abruptly stopped". THIS CHECK CAUGHT THAT CHANGE and failed correctly, which is the whole point of it.
Start-Sleep -Milliseconds 4200
$stoppedHash = TransportHash $h
Write-Output "smoke: transport idle $idleHash  playing $playingHash  stopped $stoppedHash"
if ($playingHash -eq $idleHash) {
  Write-Output "smoke: FAIL -- the transport never advanced, so the play click did nothing"
  Get-Process akseq-qt -ErrorAction SilentlyContinue | Stop-Process -Force
  exit 1
}
if ($stoppedHash -ne $idleHash) {
  Write-Output "smoke: FAIL -- STOP DID NOT STOP: the transport did not return to where it started"
  Get-Process akseq-qt -ErrorAction SilentlyContinue | Stop-Process -Force
  exit 1
}
Write-Output "smoke: play advances the transport, and STOP RETURNS IT - the ring-out finishes"
# PROOF HOOK ($env:SMOKE_FORCE_MAIN_THROW=1): an UNCAUGHT failure in the main body must still clean up
# its own process. Verified: exit 1, "application closed", no akseq left, and the next run starts.
if ($env:SMOKE_FORCE_MAIN_THROW) { throw "FORCED MAIN-BODY FAILURE (proof probe)" }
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
  @{ n = "notation zoom in";     f = { [Smoke]::Click($h, 1398, $notationRulerY) } },
  @{ n = "arrangement zoom out"; f = { [Smoke]::Click($h, 1397, 70) } },
  @{ n = "select track row 6";   f = { [Smoke]::Click($h, 420, 270) } },
  @{ n = "switch song";          f = { [void][Smoke]::SendMessage($list, 0x0186, [IntPtr]7, [IntPtr]0); [void][Smoke]::PostMessage($h, 0x0111, [IntPtr](1 -bor (1 -shl 16)), $list) } },
  @{ n = "another song";         f = { [void][Smoke]::SendMessage($list, 0x0186, [IntPtr]20, [IntPtr]0); [void][Smoke]::PostMessage($h, 0x0111, [IntPtr](1 -bor (1 -shl 16)), $list) } },
  @{ n = "stop Space";           f = { [Smoke]::Key($h, 0x20) } },
  @{ n = "Home";                 f = { [Smoke]::Key($h, 0x24) } },
  @{ n = "arrow keys";           f = { [Smoke]::Key($h, 0x25); [Smoke]::Key($h, 0x26); [Smoke]::Key($h, 0x27); [Smoke]::Key($h, 0x28) } },
  @{ n = "PageDown";             f = { [Smoke]::Key($h, 0x22) } },
  # NO TEMPO STEPS. There were eight, then four, and the user asked twice why the same field is tested
  # on every run. The inline tempo parser has its own tests; this script is for the things being
  # CHANGED, and what it exercises now is the transport, the tabs, the lists and the export.
  @{ n = "meter click";          f = { [Smoke]::Click($h, $meterX, $ribbonY) } },
  @{ n = "meter click again";    f = { [Smoke]::Click($h, $meterX, $ribbonY) } },
  @{ n = "seek ruler click";     f = { [Smoke]::Click($h, 700, $notationRulerY) } },
  @{ n = "seek ruler drag";      f = { [Smoke]::Drag($h, 700, $notationRulerY, 900, $notationRulerY) } },
  @{ n = "divider drag";         f = { [Smoke]::Drag($h, 700, $dividerY, 700, $dividerY - 60) } },
  @{ n = "divider drag back";    f = { [Smoke]::Drag($h, 700, $dividerY - 60, 700, $dividerY + 20) } },
  # Undo and redo of a LENGTH-CHANGING edit, through the toolbar buttons rather than Ctrl+Z, because
  # the handler reads GetKeyState for the modifier and posted keys cannot set that. An insert moves
  # every byte after it, and the shifts that describe those moves are committed WITH the state - so
  # undoing must restore them too. Getting that wrong corrupts exactly the bytes nobody models.
  #
  # The coordinates come from the layout arithmetic, NOT from guessing at a screenshot: the buttons are
  # laid out right to left from width-14, each consuming its width plus a 6px gap. For a 1424-wide
  # client that is Undo 1084..1146, Redo 1152..1214, Export WAV 1220..1312, Export PSF 1318..1410.
  # An earlier version of this file used 1311 and 1379 for undo and redo, which are Export WAV and
  # Export - so it clicked the wrong buttons, tested nothing, and wrote a 45 MB WAV into the fixtures.
  @{ n = "select a note";        f = { [Smoke]::Click($h, 874, 717) } },
  @{ n = "Insert (length)";      f = { [Smoke]::Key($h, 0x2D) } },
  @{ n = "undo the insert";      f = { [Smoke]::Click($h, $undoX, $rowY) } },
  @{ n = "undo again";           f = { [Smoke]::Click($h, $undoX, $rowY) } },
  @{ n = "redo";                 f = { [Smoke]::Click($h, $redoX, $rowY) } },
  @{ n = "redo again";           f = { [Smoke]::Click($h, $redoX, $rowY) } },
  @{ n = "undo (empty stack)";   f = { [Smoke]::Click($h, $undoX, $rowY) } },
  @{ n = "Insert after undo";    f = { [Smoke]::Key($h, 0x2D) } },
  @{ n = "Delete after that";    f = { [Smoke]::Key($h, 0x2E) } },
  @{ n = "undo the delete";      f = { [Smoke]::Click($h, $undoX, $rowY) } },
  # The sidebar tabs. Verified through the list control's own state rather than through a picture of
  # the window: the tab that is showing decides what that control holds, so LB_GETCOUNT answers the
  # question directly. Coordinates are CLIENT - PostMessage's lParam is client space, and adding the
  # frame offset here would send every click 30-odd pixels down and to the right, which is exactly the
  # mistake a hand-run harness made while this was being built.
  @{ n = "tab instruments"; f = {
       [Smoke]::Click($h, 100, 46); Start-Sleep -Milliseconds 900
       $n = [int][Smoke]::SendMessage($list, 0x018B, [IntPtr]0, [IntPtr]0)
       Write-Output "smoke:   instruments tab lists $n rows"
       # PROOF HOOK ($env:SMOKE_FORCE_STEP_FAIL=1): a failing STEP must clean up too. Verified: exit 1,
       # "application closed", no akseq left, and the next run starts instead of refusing.
       if ($env:SMOKE_FORCE_STEP_FAIL) { throw "FORCED STEP FAILURE (proof probe)" }
       if ($n -lt 2) { throw "the instruments tab listed $n rows; it should list the bank's articulations" }
     } },
  @{ n = "tab sequencer"; f = {
       # RETRY THE TAB CLICK. A single click here left the tab unchanged often enough that the list was
       # still visible - and because the previous version of this step only counted rows, and LB_GETCOUNT
       # answers for a HIDDEN listbox, it passed while the tab had never switched. The failure then
       # appeared much later as "the click did not even move the listbox selection", pointing at the
       # click instead of at the tab. Retry until the list is actually hidden, then assert.
       for ($i = 0; $i -lt 12 -and [Smoke]::IsWindowVisible($list); $i++) {
         [Smoke]::Click($h, 100, 72)
         Start-Sleep -Milliseconds 250
       }
       Start-Sleep -Milliseconds 400
       # The SEQUENCER tab deliberately has NO list: the arrangement pane already puts every channel on
       # its own row, so a second numbered list of the same tracks was duplication and the user asked
       # for it to go. Hiding it also has to be checked, because a list that is merely empty but still
       # visible would sit over the pane and swallow clicks meant for the notes.
       $visible = [Smoke]::IsWindowVisible($list)
       $n = [int][Smoke]::SendMessage($list, 0x018B, [IntPtr]0, [IntPtr]0)
       Write-Output "smoke:   sequencer tab list visible=$visible rows=$n"
       if ($visible) { throw "the sequencer tab still shows the channel list; it was removed" }
     } },
  @{ n = "tab songs again"; f = {
       [Smoke]::Click($h, 100, 20); Start-Sleep -Milliseconds 900
       $n = [int][Smoke]::SendMessage($list, 0x018B, [IntPtr]0, [IntPtr]0)
       # VISIBLE, not merely populated. LB_GETCOUNT answers for a hidden listbox, so asserting the row
       # count here passed while the list was still hidden by the SEQUENCER tab - and the failure did not
       # appear until much later, as "the click did not even move the listbox selection", which pointed
       # at the click instead of at the tab that never switched back.
       $vis = [Smoke]::IsWindowVisible($list)
       Write-Output "smoke:   songs tab lists $n rows, visible=$vis"
       if ($n -lt 1) { throw "the songs tab listed $n rows after switching back" }
       if (-not $vis) { throw "the songs tab did not bring the list back; it is still hidden" }
     } }
)

$died = $null
# A THROWN STEP MUST NOT LEAVE THE APPLICATION RUNNING. The user asked for this directly: a harness that
# exits on a failure and leaves a window sitting on their desktop is a harness they have to clean up
# after. The catch kills it and re-reports, so the step's own message is not lost.
try {
  foreach ($step in $steps) {
    & $step.f
    Start-Sleep -Milliseconds 450
    $proc.Refresh()
    if ($proc.HasExited) { $died = $step.n; break }
  }
} catch {
  Get-Process akseq-qt -ErrorAction SilentlyContinue | Stop-Process -Force
  Write-Output "smoke: FAIL -- $($_.Exception.Message)"
  Write-Output "smoke: application closed"
  exit 1
}

if ($died) {
  Write-Output "smoke: FAIL -- the application died on '$died'"
  # READ THE EXIT CODE AND THE EVENT LOG BEFORE KILLING ANYTHING. This block used to kill first and
  # then say only "the application died", which is the one fact that needs no reporting.
  Report-AkseqDeath ([int]$proc.Id) $proc.ExitCode
  Write-Output "smoke: stderr follows"
  Get-Content $errLog -ErrorAction SilentlyContinue | Select-Object -First 20
  Get-Process akseq-qt -ErrorAction SilentlyContinue | Stop-Process -Force
  exit 1
}

# --- does clicking the song list actually change the song? -------------------------------------------
#
# This is the check that was missing, and its absence is why the application shipped broken twice with
# this test green. The steps above clicked the list, but nothing looked at the result - and earlier
# versions switched songs by POSTING the notification, which worked perfectly while clicking did
# nothing. The listbox moved its own selection and the application never loaded the song.
#
# What the user sees is the song title in the header, so that is what is compared: click two different
# rows and require the title to differ. A no-op leaves it identical, which is exactly the failure.
Add-Type -AssemblyName System.Drawing
function HeaderHash([IntPtr]$win) {
  $r = Assert-WindowReadable $win 'header title'
  $bmp = New-Object System.Drawing.Bitmap(($r.Rt - $r.L), ($r.B - $r.T))
  $g = [System.Drawing.Graphics]::FromImage($bmp)
  $dc = $g.GetHdc()
  [void][Smoke]::PrintWindow($win, $dc, 2)
  $g.ReleaseHdc($dc)
  $g.Dispose()
  $crop = $bmp.Clone((New-Object System.Drawing.Rectangle(285, 34, 420, 24)), $bmp.PixelFormat)
  $ms = New-Object System.IO.MemoryStream
  $crop.Save($ms, [System.Drawing.Imaging.ImageFormat]::Bmp)
  $bytes = $ms.ToArray()
  $ms.Dispose(); $crop.Dispose(); $bmp.Dispose()
  $sha = [System.Security.Cryptography.SHA256]::Create()
  $hash = [System.BitConverter]::ToString($sha.ComputeHash($bytes)).Replace('-', '')
  $sha.Dispose()
  return $hash.Substring(0, 16)
}
$headerClickOk = $true
# Choose the target row from the ACTUAL item count and the current selection, not from fixed pixels.
# Two earlier versions of this check were wrong in ways that looked like application bugs:
#   * two fixed rows, one of which the steps above had already selected, so re-selecting the same song
#     correctly left the title unchanged;
#   * a fixed y=480, which is item 24 - past the end of a 12-song copy - so the click landed below the
#     last row and the application correctly ignored it.
# THE PRECONDITION THE CLICK DEPENDS ON. The list has to be VISIBLE to be clicked, and the SONGS tab is
# what shows it - so if it is not visible here, switch to that tab and re-check rather than clicking into
# a hidden control and reporting that the click did nothing.
for ($i = 0; $i -lt 20 -and -not [Smoke]::IsWindowVisible($list); $i++) {
  [Smoke]::Click($h, 100, 20)
  Start-Sleep -Milliseconds 250
}
if (-not [Smoke]::IsWindowVisible($list)) {
  Write-Output "smoke: FAIL -- the song list is not visible, so nothing can be clicked in it"
  Get-Process akseq-qt -ErrorAction SilentlyContinue | Stop-Process -Force
  exit 1
}
$count = [int][Smoke]::SendMessage($list, 0x018B, [IntPtr]0, [IntPtr]0)      # LB_GETCOUNT
$current = [int][Smoke]::SendMessage($list, 0x0188, [IntPtr]0, [IntPtr]0)    # LB_GETCURSEL
$itemHeight = [int][Smoke]::SendMessage($list, 0x01A1, [IntPtr]0, [IntPtr]0) # LB_GETITEMHEIGHT
if ($itemHeight -le 0) { $itemHeight = 20 }
$targetItem = if ($current -lt [int]($count / 2)) { $count - 1 } else { 0 }
# Scroll the target to the TOP of the list and click it there. Clicking at its absolute offset only
# works while the list is short enough to show it: with 30 songs, y=590 was below the control, the
# real listbox still moved the selection to the nearest item, but listProc's LB_ITEMFROMPOINT guard
# sees HIWORD != 0 and correctly refuses to load - so the selection moved and the song did not, which
# is exactly what this test reported. The application was right to ignore a click outside its list;
# the test was wrong to make one.
[void][Smoke]::SendMessage($list, 0x0197, [IntPtr]$targetItem, [IntPtr]0)   # LB_SETTOPINDEX
$targetY = [int]($itemHeight / 2)
$startHeader = HeaderHash $h
[Smoke]::ClickList($list, 70, $targetY)
# POLL, do not sleep. A fixed sleep is a proxy for "the application has handled the click", and it is a
# proxy that fails under load - which is how this script produced three different symptoms across three
# runs of the same build. SendMessage is processed by the application, so reading the selection back is
# a real answer rather than a guess; the click is re-sent if it has not taken.
#
# THE SCROLL IS RE-APPLIED BEFORE EVERY RETRY, and that is the fix for the flake this step had. It used
# to be set once, above the loop - but the application rebuilds the list when the model changes, and a
# rebuild resets the top index. So the target row drifted away from the top, every retry aimed at the
# same y and hit whatever was there instead, and the step failed with "the click did not even move the
# listbox selection" at roughly one run in four. The retry was retrying the click without restoring the
# condition the click depended on, which is not a retry.
$nowSelected = $current
$headerAfter = $startHeader
for ($i = 0; $i -lt 40; $i++) {
  Start-Sleep -Milliseconds 150
  $nowSelected = [int][Smoke]::SendMessage($list, 0x0188, [IntPtr]0, [IntPtr]0)
  $headerAfter = HeaderHash $h
  # The test is "clicking a different song loads a different song" - NOT "the selection is exactly the
  # computed row". Requiring the exact row asserted the LISTBOX'S SCROLL STATE: the application rebuilds
  # the list when the model changes, a rebuild resets the top index, and the click then lands on whatever
  # is at the top. That is the application behaving normally, and the step was failing on it while the
  # song had in fact changed. A different selection is the precondition; the header changing is the
  # behaviour.
  if ($nowSelected -ne $current -and $headerAfter -ne $startHeader) { break }
  if ($nowSelected -eq $current -and ($i % 8) -eq 7) {
    [void][Smoke]::SendMessage($list, 0x0197, [IntPtr]$targetItem, [IntPtr]0)  # LB_SETTOPINDEX
    Start-Sleep -Milliseconds 120
    [Smoke]::ClickList($list, 70, $targetY)
  }
}
Write-Output "smoke: $count songs; was showing $current, clicked item $targetItem (y=$targetY), now $nowSelected"
Write-Output "smoke: header before $startHeader"
Write-Output "smoke: header after  $headerAfter"
if ($nowSelected -eq $current) {
  Write-Output "smoke: FAIL -- the click did not move the listbox selection at all (still $current)"
  $headerClickOk = $false
} elseif ($headerAfter -eq $startHeader) {
  Write-Output "smoke: FAIL -- clicking a different song in the list did not change the displayed song"
  $headerClickOk = $false
}
if ($headerClickOk) { Write-Output "smoke: clicking the song list changes the song" }
# The application is left RUNNING: the export check below drives this same instance, and killing it
# here made that check report "the application is not running" - a fault of this script's ordering, not
# of the application.
if (-not $headerClickOk) {
  Get-Process akseq-qt -ErrorAction SilentlyContinue | Stop-Process -Force
  exit 1
}

# --- does the application still EXPORT correctly after an edit and an undo? ------------------------
#
# Survival is not correctness, and this checks a real OUTCOME.
#
# The assertion is NOT "the undone export equals the original FILE". It does not, and it should not:
# the export re-compresses, so even a no-op edit produces a different file (1413 -> 1424 bytes on the
# first song). Comparing file hashes measures zlib, not the song, and an earlier version of this check
# failed for exactly that reason while the undo was in fact correct.
#
# The right reference is an export of the SAME song that was never edited, produced by the command
# line tool. If undoing restores the model and the shifts, the two files must be identical - and that
# IS a byte-for-byte comparison, just against the right thing.
$songsBefore = @(Get-ChildItem $songs -Filter "*.minipsf" | Where-Object { $_.Name -notlike "*_edited*" })
if ($songsBefore.Count -eq 0) {
  Write-Output "smoke: no songs in the temp copy; skipping the export check"
} else {
  $source = $songsBefore[0].FullName
  $editedPath = Join-Path $songs ($songsBefore[0].BaseName + "_edited.minipsf")
  $referencePath = Join-Path $tmp "reference.minipsf"

  # The reference: the same song, exported through the same core function, with nothing changed.
  # A meter change to the meter it already has is a no-op.
  $tool = Join-Path $root "build\tools\psfinfo.exe"
  if (-not (Test-Path $tool)) { $tool = Join-Path $root "build-ui\tools\psfinfo.exe" }
  $referenceHash = $null
  if (Test-Path $tool) {
    & $tool --set-meter $source 4 4 $referencePath 2>&1 | Out-Null
    if (Test-Path $referencePath) { $referenceHash = (Get-FileHash $referencePath -Algorithm SHA256).Hash }
  }
  if (-not $referenceHash) {
    Write-Output "smoke: could not build a reference export; skipping the export check"
  } else {
    Write-Output ("smoke: reference (never edited) {0}..." -f $referenceHash.Substring(0, 16))

  # The SAME instance the steps above drove. Restarting it here was a bug in this script: the new
  # process had different state and a different song, so the script reported that the application had
  # not exported when in fact it had never been asked to. And the same instance means the PID this
  # script STARTED, not whatever `Get-Process akseq-qt` happens to answer first.
  $proc = Get-Process -Id $launched.Id -ErrorAction SilentlyContinue
  if (-not $proc) {
    Write-Output "smoke: FAIL -- the application is not running for the export check"
    exit 1
  }
  $h2 = $h
  $list2 = $list
  # Select the first song by CLICKING it - see the note by the click steps above.
  #
  # AND MOVE AWAY AND BACK FIRST. The steps above include an Insert and a Delete, which are
  # LENGTH-CHANGING edits, and those set the song's dirty flag; nothing in this script cleared it, and
  # re-clicking the song that is already open is a no-op, so loadSong never ran and dirty stayed true.
  # That made the export check below blind to whether the METER click alone marks the song dirty.
  #
  # The selection is READ BACK after each click, because "the click worked" is exactly the assumption
  # that hid this: a click that misses leaves the previous song and its dirty flag in place, and the
  # export then succeeds for a reason that has nothing to do with what is being tested.
  #
  # THE ROWS ARE DERIVED, NOT ASSUMED. This used to click fixed y positions and require the result to
  # be 0 -> 2 -> 0, which is two separate assumptions that both fail in a normal run:
  #   * that the list is SCROLLED TO THE TOP, so the top visible row is item 0 - it is not, because the
  #     steps above use LB_SETCURSEL on items 7 and 20 and the list scrolls to follow, and the song
  #     selection check clicks item 29; measured: the export check saw 15 -> 17 -> 15;
  #   * that the steps left item 0 SELECTED - they do not.
  # So the top index is set explicitly, and the two rows clicked are chosen to be DIFFERENT from what is
  # currently selected. What is asserted is the property the check actually needs - a click on a
  # different row changes the selection, twice, and therefore forces a fresh load with dirty false -
  # rather than a literal index that only holds when the whole run happens to end where it started.
  # LB_SETTOPINDEX / LB_GETTOPINDEX / LB_GETCOUNT / LB_GETCURSEL.
  [void][Smoke]::SendMessage($list2, 0x0197, [IntPtr]0, [IntPtr]0)           # scroll the list to the top
  Start-Sleep -Milliseconds 300
  $itemH = [int][Smoke]::SendMessage($list2, 0x01A1, [IntPtr]0, [IntPtr]0)   # LB_GETITEMHEIGHT
  if ($itemH -le 0) { $itemH = 20 }
  $songCount = [int][Smoke]::SendMessage($list2, 0x018B, [IntPtr]0, [IntPtr]0)  # LB_GETCOUNT
  $visible = [int]([Math]::Max(1, [Math]::Floor(([int]$clientRect.B - 60) / $itemH)))
  $rows = @()
  foreach ($i in 0, 1, 2, 3) { if ($i -lt $songCount -and $i -lt $visible) { $rows += $i } }
  if ($rows.Count -lt 2) {
    Write-Output "smoke: FAIL -- the song list shows $($rows.Count) clickable row(s) of $songCount; the"
    Write-Output "            export check needs two different songs to click."
    Get-Process akseq-qt -ErrorAction SilentlyContinue | Stop-Process -Force
    exit 1
  }
  $before = [int][Smoke]::SendMessage($list2, 0x0188, [IntPtr]0, [IntPtr]0)  # LB_GETCURSEL
  $rowA = ($rows | Where-Object { $_ -ne $before } | Select-Object -First 1)
  if ($null -eq $rowA) { $rowA = $rows[0] }
  [Smoke]::ClickList($list2, 70, ($rowA * $itemH) + [int]($itemH / 2))       # a different song
  Start-Sleep -Seconds 2
  $middle = [int][Smoke]::SendMessage($list2, 0x0188, [IntPtr]0, [IntPtr]0)
  $rowB = ($rows | Where-Object { $_ -ne $middle } | Select-Object -First 1)
  if ($null -eq $rowB) { $rowB = $rows[0] }
  [Smoke]::ClickList($list2, 70, ($rowB * $itemH) + [int]($itemH / 2))       # and a different one again
  $after = -2
  for ($i = 0; $i -lt 40 -and $after -ne $rowB; $i++) {
    Start-Sleep -Milliseconds 150
    $after = [int][Smoke]::SendMessage($list2, 0x0188, [IntPtr]0, [IntPtr]0)
  }
  Write-Output "smoke: song selection for the export check: $before -> $middle (clicked row $rowA) -> $after (clicked row $rowB)"
  if ($middle -eq $before -or $after -eq $middle) {
    Write-Output "smoke: FAIL -- the export check could not force a fresh load, so the dirty flag is not known to start false"
    Write-Output "            (a click on a different row must change the selection; $before -> $middle -> $after did not)"
    Get-Process akseq-qt -ErrorAction SilentlyContinue | Stop-Process -Force
    exit 1
  }

  Remove-Item $editedPath -Force -ErrorAction SilentlyContinue
  # The METER button, not a note click: cycling the meter is an edit that needs no selection, and the
  # Export button is disabled until there is one. A note click depends on hitting a note at the right
  # pixel and on the song that happens to be open.
  [Smoke]::Click($h2, $meterX, $ribbonY); Start-Sleep -Milliseconds 900     # meter -> an edit
  # RETRY the export click until the file appears. The Export control is disabled until the song is
  # dirty, so a click that arrives before the meter edit has landed does nothing at all - and a fixed
  # sleep cannot tell "not dirty yet" from "export failed". Retrying can.
  $afterEdit = $null
  for ($i = 0; $i -lt 25 -and -not $afterEdit; $i++) {
    [Smoke]::Click($h2, $exportX, $rowY)
    Start-Sleep -Milliseconds 400
    if (Test-Path $editedPath) { $afterEdit = (Get-FileHash $editedPath -Algorithm SHA256).Hash }
  }

  [Smoke]::Click($h2, $undoX, $rowY); Start-Sleep -Milliseconds 900 # Undo
  Remove-Item $editedPath -Force -ErrorAction SilentlyContinue
  $afterUndo = $null
  for ($i = 0; $i -lt 25 -and -not $afterUndo; $i++) {
    [Smoke]::Click($h2, $exportX, $rowY)
    Start-Sleep -Milliseconds 400
    if (Test-Path $editedPath) { $afterUndo = (Get-FileHash $editedPath -Algorithm SHA256).Hash }
  }

  Get-Process akseq-qt -ErrorAction SilentlyContinue | Stop-Process -Force

  Write-Output ("smoke: export after edit  {0}" -f $(if ($afterEdit) { "written" } else { "NOT WRITTEN" }))
  Write-Output ("smoke: export after undo  {0}" -f $(if ($afterUndo) { "written" } else { "NOT WRITTEN" }))
  if ($afterEdit -and $afterUndo) {
    Write-Output ("smoke:   the two exports differ from EACH OTHER: {0}  (if false, the undo click did nothing)" -f ($afterEdit -ne $afterUndo))
  }
  if ($afterEdit) { Write-Output ("smoke:   edited {0}..." -f $afterEdit.Substring(0, 16)) }
  if ($afterUndo) { Write-Output ("smoke:   undone {0}..." -f $afterUndo.Substring(0, 16)) }

  $exportOk = $true
  if (-not $afterEdit) {
    Write-Output "smoke: FAIL -- the export after an edit produced no file"
    $exportOk = $false
  } elseif ($afterEdit -eq $referenceHash) {
    Write-Output "smoke: FAIL -- the export after an edit equals the never-edited reference, so the edit did not take"
    $exportOk = $false
  }
  if (-not $afterUndo) {
    Write-Output "smoke: FAIL -- the export after undo produced no file"
    $exportOk = $false
  } elseif ($afterUndo -ne $referenceHash) {
    Write-Output "smoke: FAIL -- undo did not restore the song: the export differs from the never-edited reference"
    $exportOk = $false
  }
  if (-not $exportOk) { exit 1 }
  Write-Output "smoke: the edit changed the export and the undo restored it, byte-for-byte against the reference"
  }
}

# stderr is checked even on a clean exit: an assert that the debug CRT routes to a dialog rather than
# an abort would otherwise pass silently.
$noise = Get-Content $errLog -ErrorAction SilentlyContinue |
  Where-Object { $_ -match 'assert|Assertion|invalid parameter|out of range|Expression:' }
if ($noise) {
  Write-Output "smoke: FAIL -- the application survived but reported a fault"
  $noise | Select-Object -First 20
  Stop-SmokeApp
  exit 1
}

# --- and the user's own fixtures must be EXACTLY as they were ---------------------------------------
#
# This script runs against a copy, but the application writes an export beside its SOURCE, and its
# source comes from a saved setting if no folder was given. A run that pointed it at the real fixtures
# left a 101 The Prelude_edited.minipsf among them, which broke the golden-digest gate - correctly, but
# a day later and for a reason that looked nothing like the cause. Comparing the directory before and
# after turns that into an immediate, obvious failure.
$after = @(Get-ChildItem $fixturePath -File | Select-Object -ExpandProperty Name | Sort-Object)
$diff = Compare-Object $fixtureBefore $after
if ($diff) {
  Write-Output "smoke: FAIL -- the run changed the REAL fixtures, which it must never do"
  $diff | ForEach-Object { Write-Output ("  {0} {1}" -f $_.SideIndicator, $_.InputObject) }
  Stop-SmokeApp
  exit 1
}

# And an invariant, not just a comparison: the fixture directory holds songs and the sample bank, and
# nothing else. Comparing before and after only catches what a run creates itself, and a stray export
# can be written by ANY run of the application - one launched by hand with no folder argument picks up
# its saved setting and writes beside a real song. That is how 101 The Prelude_edited.minipsf got in
# here at 5:31 PM and broke the golden-digest gate.
#
# `instruments.txt` IS PART OF THE BANK, not a stray export, and it has to be named here.
#
# It is the instrument/sample model's manifest (docs/12), written by `saveInstrumentModel` DELIBERATELY
# beside `names.json` - `instrumentModelPathFor` says why: "the sample data belongs to the bank rather
# than to one song". So it is the same class of file as `names.json` and `origins.json`, which this
# allow-list already names, and a run that commits an instrument edit leaves it here exactly as those
# two are left here. It first appeared in the fixture folder on 2026-10-06 21:21, from a hand-run of the
# application, and made this gate report a defect that did not exist - the false failure this project
# keeps paying for. The guard itself is still worth having: it is what catches a real stray export.
$unexpected = $after | Where-Object { $_ -notmatch '\.(minipsf|psflib)$' -and $_ -notmatch '^(names|origins|instruments)\.json$' -and $_ -ne 'instruments.txt' }
if ($unexpected) {
  Write-Output "smoke: FAIL -- the fixture directory holds files that are not songs or sample banks"
  $unexpected | ForEach-Object { Write-Output "  $_" }
  Write-Output "smoke: (an export written beside a real song lands here; launch the application with an"
  Write-Output "smoke:  explicit folder so it cannot pick up a saved one pointing at these fixtures)"
  Stop-SmokeApp
  exit 1
}
Write-Output "smoke: the real fixtures are unchanged and hold only songs and sample banks ($($after.Count) files)"

Get-Process akseq-qt -ErrorAction SilentlyContinue | Stop-Process -Force
Write-Output "smoke: application closed"
Write-Output "smoke: PASS -- survived all $($steps.Count) steps with a clean stderr"
exit 0
} finally {
  # AUDIT 04 S-04: restore the user's settings exactly as found. A path that did not exist before the run is
  # removed again (the run may have created it), so "no settings" is preserved as faithfully as "these
  # settings". This runs on every exit path, including the failure `exit`s inside the try block.
  foreach ($s in $smokeSettings) {
    if ($s.Backup -and (Test-Path -LiteralPath $s.Backup)) {
      $dir = Split-Path -Parent $s.Path
      if ($dir) { New-Item -ItemType Directory -Force -Path $dir | Out-Null }
      Copy-Item -LiteralPath $s.Backup -Destination $s.Path -Force
    } else {
      Remove-Item -LiteralPath $s.Path -Force -ErrorAction SilentlyContinue
    }
  }
  Remove-Item -LiteralPath $smokeBackupDir -Recurse -Force -ErrorAction SilentlyContinue
}
