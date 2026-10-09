# Akao Sequencer - take a picture of the running application, and refuse to lie about it.
#
# WHY THIS EXISTS. Five rounds of GUI work produced five broken instruments of mine, and the last two
# were both in capture code:
#
#   * a crop that began at y=870 on a window 861 pixels tall. Out of bounds, so the "control" was stable
#     because both captures were BLANK - passing meant nothing;
#   * a whole-window hash comparison, where the window animates (transport clock, playhead) so "the hash
#     changed" was true before anything was clicked.
#
# Both are one-line mistakes and both are invisible in the result. So this tool does three things a raw
# PrintWindow call does not:
#
#   1. IT ASSERTS ITS OWN BOUNDS. Every region is checked against the bitmap before the crop, and a
#      region that does not fit is a loud failure rather than a blank image.
#   2. IT CAN CHECK ITS OWN STABILITY. `-Mode control` captures twice with nothing in between and says
#      whether that REGION is still. A region that moves is not usable as an observable, and finding
#      that out has to cost one command rather than a wrong conclusion.
#   3. IT REPORTS WHAT IT ACTUALLY CAPTURED. The bitmap size, the client origin it derived, and the
#      region in bitmap coordinates, every time - so a mismatch is visible in the output.
#
# REGIONS ARE IN CLIENT COORDINATES, because that is where the application's own geometry lives. The
# frame offset is DERIVED from the window and client rectangles rather than hard-coded: this project has
# hard-coded (16, 39) in several places and been wrong about it more than once.
#
#   pwsh tools/gui_shot.ps1 -Mode info
#   pwsh tools/gui_shot.ps1 -Mode control -Region 0,0,700,26
#   pwsh tools/gui_shot.ps1 -Mode shot    -Region 268,80,900,300 -Out scratch\shot.png
#   pwsh tools/gui_shot.ps1 -Mode click   -Region 268,80,900,300 -Click 800,300 -Out scratch\after.png
#
# Exit code 0 = the capture happened and passed its checks. 1 = it did not, and the reason is printed.

[CmdletBinding()]
param(
  [ValidateSet('info', 'control', 'shot', 'click')]
  [string]$Mode = 'info',
  # x,y,w,h in CLIENT coordinates. Omit for the whole client area.
  [string]$Region = '',
  # x,y in CLIENT coordinates, for -Mode click.
  [string]$Click = '',
  [string]$Out = '',
  # The Qt shell's process name. It was 'akseq' for the retired Win32 shell; a stale default would have
  # captured nothing and reported a missing process rather than a wrong target.
  [string]$ProcessName = 'akseq-qt',
  [int]$SettleMs = 900
)

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
Add-Type @"
using System;
using System.Runtime.InteropServices;
public class GuiShot {
  [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr dc, uint f);
  public static void Click(IntPtr h, int x, int y) {
    IntPtr lp = (IntPtr)((y << 16) | (x & 0xFFFF));
    // wParam 1 is MK_LBUTTON. Posting 0 is a different message and the application may ignore it -
    // a mistake this project made and spent a round on.
    PostMessage(h, 0x0201, (IntPtr)1, lp); System.Threading.Thread.Sleep(220);
    PostMessage(h, 0x0202, (IntPtr)0, lp); System.Threading.Thread.Sleep(220); }
  public struct RECT { public int Left, Top, Right, Bottom; }
}
"@

$proc = Get-Process $ProcessName -ErrorAction SilentlyContinue | Select-Object -First 1
if (-not $proc) { Write-Output "gui_shot: FAIL - '$ProcessName' is not running"; exit 1 }
$h = $proc.MainWindowHandle
if ($h -eq [IntPtr]::Zero) { Write-Output "gui_shot: FAIL - '$ProcessName' has no main window"; exit 1 }

$wr = New-Object GuiShot+RECT; [void][GuiShot]::GetWindowRect($h, [ref]$wr)
$cr = New-Object GuiShot+RECT; [void][GuiShot]::GetClientRect($h, [ref]$cr)

# DERIVED, not hard-coded. A window's frame is symmetric horizontally; vertically the caption sits above
# the client and a border below, and the total is what the difference gives.
$borderX = [int](($wr.Right - $wr.Left - $cr.Right) / 2)
$borderY = [int](($wr.Bottom - $wr.Top) - $cr.Bottom)

function Parse-Pair([string]$text, [string]$what) {
  $parts = $text -split ','
  if ($parts.Count -ne 2) { throw "gui_shot: -$what must be 'x,y', got '$text'" }
  return @([int]$parts[0], [int]$parts[1])
}

function Take-Shot {
  # WINDOW size, not client size. PrintWindow draws the frame INSIDE the bitmap, so a client-sized
  # bitmap loses the bottom `borderY` pixels of the client - which is where this application puts its
  # status line. Capturing at window size keeps the whole client, and the client origin is then the
  # derived frame offset rather than a guess.
  $bmp = New-Object System.Drawing.Bitmap(($wr.Right - $wr.Left), ($wr.Bottom - $wr.Top))
  $g = [System.Drawing.Graphics]::FromImage($bmp)
  $dc = $g.GetHdc(); [void][GuiShot]::PrintWindow($h, $dc, 0); $g.ReleaseHdc($dc)
  $g.Dispose()
  return $bmp
}

function Region-Bitmap($bmp) {
  if ([string]::IsNullOrWhiteSpace($Region)) {
    return (New-Object System.Drawing.Rectangle -ArgumentList 0, 0, $bmp.Width, $bmp.Height)
  }

  $parts = $Region -split ','
  if ($parts.Count -ne 4) { throw "gui_shot: -Region must be 'x,y,w,h', got '$Region'" }
  # CLIENT coordinates in; bitmap coordinates out. The client origin inside the capture is the frame.
  $x = [int]$parts[0] + $borderX
  $y = [int]$parts[1] + $borderY
  $w = [int]$parts[2]
  $hh = [int]$parts[3]
  # THE CHECK THAT WOULD HAVE CAUGHT THE BUG THIS TOOL EXISTS FOR.
  if ($w -le 0 -or $hh -le 0) { throw "gui_shot: -Region has a non-positive size ($w x $hh)" }
  if ($x -lt 0 -or $y -lt 0 -or ($x + $w) -gt $bmp.Width -or ($y + $hh) -gt $bmp.Height) {
    throw ("gui_shot: -Region {0} is OUTSIDE the capture. In bitmap coordinates that is x={1} y={2} w={3} h={4}, " +
           "but the capture is only {5}x{6} (client {7}x{8}, frame {9},{10}). A crop that does not fit " +
           "produces a blank image, and a blank image is stable - which is how this went unnoticed before.") -f `
           $Region, $x, $y, $w, $hh, $bmp.Width, $bmp.Height, $cr.Right, $cr.Bottom, $borderX, $borderY
  }
  return (New-Object System.Drawing.Rectangle -ArgumentList $x, $y, $w, $hh)
}

function Shot-Hash([string]$save) {
  $bmp = Take-Shot
  $rect = Region-Bitmap $bmp
  $crop = New-Object System.Drawing.Bitmap -ArgumentList $rect.Width, $rect.Height
  $g = [System.Drawing.Graphics]::FromImage($crop)
  $g.DrawImage($bmp, (New-Object System.Drawing.Rectangle -ArgumentList 0, 0, $rect.Width, $rect.Height), $rect, [System.Drawing.GraphicsUnit]::Pixel)
  $g.Dispose()
  if (-not [string]::IsNullOrWhiteSpace($save)) { $crop.Save((Join-Path (Get-Location) $save), [System.Drawing.Imaging.ImageFormat]::Png) }
  $ms = New-Object System.IO.MemoryStream
  $crop.Save($ms, [System.Drawing.Imaging.ImageFormat]::Png)
  $hash = [System.Security.Cryptography.SHA256]::Create().ComputeHash($ms.ToArray())
  $ms.Dispose(); $crop.Dispose(); $bmp.Dispose()
  return (($hash | ForEach-Object { $_.ToString('x2') }) -join '').Substring(0, 16)
}

Write-Output ("gui_shot: window {0},{1} {2}x{3}   client {4}x{5}   frame {6},{7}" -f `
  $wr.Left, $wr.Top, ($wr.Right - $wr.Left), ($wr.Bottom - $wr.Top), $cr.Right, $cr.Bottom, $borderX, $borderY)

switch ($Mode) {
  'info' {
    # Report every band the app draws in, so a region can be chosen from knowledge rather than guesswork.
    foreach ($band in @(
      @{ n = 'whole client';  r = "0,0,$($cr.Right),$($cr.Bottom)" },
      @{ n = 'sidebar';       r = "0,0,268,$($cr.Bottom)" },
      @{ n = 'status strip';  r = "0,$($cr.Bottom - 30),700,28" },
      @{ n = 'header';        r = "268,0,$($cr.Right - 268),100" },
      @{ n = 'panes';         r = "268,100,$($cr.Right - 268),$($cr.Bottom - 140)" }
    )) {
      $save = $band.r
      $null = $save
      Write-Output ("  {0,-14} client {1}" -f $band.n, $band.r)
    }
  }
  'control' {
    $a = Shot-Hash ''
    Start-Sleep -Milliseconds $SettleMs
    $b = Shot-Hash ''
    Write-Output "  control: $a then $b"
    if ($a -ne $b) {
      Write-Output "  gui_shot: FAIL - this region is NOT STILL. It animates, so a change in it cannot be"
      Write-Output "            attributed to anything you do. Choose a region with no clock, playhead or"
      Write-Output "            level meter in it, or pause playback first."
      exit 1
    }
    Write-Output "  gui_shot: OK - this region is still, so a change in it means something"
  }
  'shot' {
    $hash = Shot-Hash $Out
    Write-Output "  shot: $hash$(if ($Out) { "  -> $Out" })"
  }
  'click' {
    if ([string]::IsNullOrWhiteSpace($Click)) { Write-Output "gui_shot: FAIL - -Mode click needs -Click x,y"; exit 1 }
    # The control FIRST. A click measured against a moving baseline measures the baseline.
    $before1 = Shot-Hash ''
    Start-Sleep -Milliseconds $SettleMs
    $before2 = Shot-Hash ''
    if ($before1 -ne $before2) {
      Write-Output "  gui_shot: FAIL - the region animates ($before1 -> $before2), so a before/after"
      Write-Output "            comparison cannot attribute anything to the click. Pick a still region."
      exit 1
    }
    $pt = Parse-Pair $Click 'Click'
    [GuiShot]::Click($h, $pt[0], $pt[1])
    Start-Sleep -Milliseconds 1200
    $after = Shot-Hash $Out
    Write-Output "  click $($pt[0]),$($pt[1]):  before $before2  after $after"
    if ($after -ne $before2) { Write-Output "  gui_shot: the region CHANGED after the click" }
    else { Write-Output "  gui_shot: the region did NOT change - the click missed, or did nothing" }
  }
}
exit 0
