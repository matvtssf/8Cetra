# A mouse DRAG against the running app: down, a few moves, up.
#
# gui_shot.ps1 only posts a click, and the two features that have to be verified by hand - a lane value
# dragged with the mouse and an envelope field dragged with the mouse - are drags, not clicks. A click
# test that only presses and releases would pass whether or not the drag code works.
#
#   pwsh tools/gui_drag.ps1 -From '800,640' -To '800,700' [-Steps 6] [-ProcessName akseq]
param(
  [Parameter(Mandatory = $true)][string]$From,
  [Parameter(Mandatory = $true)][string]$To,
  [int]$Steps = 6,
  [string]$ProcessName = 'akseq-qt'
)
$ErrorActionPreference = 'Stop'
Add-Type @"
using System;
using System.Runtime.InteropServices;
public class GuiDrag {
  [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
  public static void Down(IntPtr h, int x, int y) { PostMessage(h, 0x0201, (IntPtr)1, (IntPtr)((y << 16) | (x & 0xFFFF))); }
  public static void Move(IntPtr h, int x, int y) { PostMessage(h, 0x0200, (IntPtr)1, (IntPtr)((y << 16) | (x & 0xFFFF))); }
  public static void Up(IntPtr h, int x, int y)   { PostMessage(h, 0x0202, (IntPtr)0, (IntPtr)((y << 16) | (x & 0xFFFF))); }
}
"@
$proc = Get-Process $ProcessName -ErrorAction SilentlyContinue | Select-Object -First 1
if (-not $proc) { Write-Output "gui_drag: FAIL - '$ProcessName' is not running"; exit 1 }
$h = $proc.MainWindowHandle
function Pair([string]$t) { $p = $t -split ','; return @([int]$p[0], [int]$p[1]) }
$a = Pair $From
$b = Pair $To
[GuiDrag]::Down($h, $a[0], $a[1]); Start-Sleep -Milliseconds 250
for ($i = 1; $i -le $Steps; ++$i) {
  $x = [int]($a[0] + ($b[0] - $a[0]) * $i / $Steps)
  $y = [int]($a[1] + ($b[1] - $a[1]) * $i / $Steps)
  [GuiDrag]::Move($h, $x, $y); Start-Sleep -Milliseconds 120
}
[GuiDrag]::Up($h, $b[0], $b[1]); Start-Sleep -Milliseconds 400
Write-Output ("gui_drag: dragged {0} -> {1} in {2} steps" -f $From, $To, $Steps)
exit 0
