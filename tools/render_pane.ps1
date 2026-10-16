# render_pane.ps1 — render the notation pane offscreen and save it as a PNG.
#
# WHY THIS EXISTS. `--screenshot` captures the whole window, and the notation pane is only ~300px tall
# against a FIXED 88-key range (keys 21..108), so a note in the middle of the keyboard is below the pane's
# bottom edge. The pane's vertical scroll is not reachable from the command line, so no amount of cropping
# the screenshot finds it — which is exactly how a pitch-slide bend came to be reported as "the notes
# don't bend" while the bend code was in fact running. This drives the pane directly: the same class, the
# same paint path, the same layout function, with the scale and the scroll chosen by the caller.
#
# AGENTS.md section 5 requires a LOOK at anything visual. For this pane, this is how you look.
#
#     pwsh -NoProfile -File tools/render_pane.ps1 -Song "FF7PSF/415 The Birth of God.minipsf" -Track 2 `
#          -Ppt 2.0 -ScrollX 8342 -ScrollY 164 -Out scratch/note.png
#
# It links the real PianoRollView, theme and helper objects from the build tree, so what it renders is the
# shipped paint code. It does NOT build the application first, so run this only against a tree where
# `ninja -C build-ui` has succeeded — otherwise it renders a stale picture, which is worse than none.
param(
  [string]$BuildDir = 'build-ui',
  [Parameter(Mandatory = $true)][string]$Song,
  [int]$Track = 1,
  [double]$Ppt = 2.0,
  [double]$VZoom = 1.0,
  [int]$ScrollX = 0,
  [int]$ScrollY = 0,
  [Parameter(Mandatory = $true)][string]$Out,
  [int]$SelectEvent = -1,
  # An optional press in viewport coordinates. A press on a note arms a note drag, which is what draws the
  # dashed preview rim; this is how that rim is checked without a mouse.
  [int]$PressX = -1,
  [int]$PressY = -1
)

$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
$build = Join-Path $repo $BuildDir
$source = Join-Path $PSScriptRoot 'render_pane.cpp'

if (-not (Test-Path -LiteralPath $build)) { throw "no build tree at $build — run ninja -C $BuildDir first" }
if (-not (Test-Path -LiteralPath (Join-Path $repo $Song))) { throw "no song at $Song (fixtures are user-supplied)" }

# The Qt root comes from the build tree's own cache, so this follows the tree rather than a hard-coded path.
$prefix = $null
foreach ($line in Get-Content -LiteralPath (Join-Path $build 'CMakeCache.txt')) {
  if ($line -match '^CMAKE_PREFIX_PATH:.*=(.+)$') { $prefix = $Matches[1].Trim(); break }
}
if (-not $prefix) { throw "CMAKE_PREFIX_PATH is not in $build\CMakeCache.txt; cannot find Qt" }
$qtInclude = Join-Path $prefix 'include'

# The compiler, linker and Qt DLL directory, the same way every other tool here gets them.
. (Join-Path $PSScriptRoot 'devshell.ps1')

$obj = Join-Path $repo 'scratch\render_pane.obj'
$exe = Join-Path $repo 'scratch\render_pane.exe'
New-Item -ItemType Directory -Force -Path (Split-Path -Parent $obj) | Out-Null

& cl /nologo /std:c++20 /Zc:__cplusplus /EHsc /MD /W4 /permissive- /utf-8 `
  /I (Join-Path $repo 'ui') /I (Join-Path $repo 'core\include') `
  /I (Join-Path $build 'ui\akseq-qt_autogen\include') `
  /I $qtInclude /I (Join-Path $qtInclude 'QtCore') /I (Join-Path $qtInclude 'QtGui') `
  /I (Join-Path $qtInclude 'QtWidgets') `
  "/Fo:$obj" /c $source
if ($LASTEXITCODE -ne 0) { throw "render_pane.cpp did not compile" }

# THE LINK LINE IS TAKEN FROM NINJA, not written out here: it is the application's own object list and
# libraries, so this tool cannot drift from what the application is built from. Only `main.cpp.obj` is
# swapped for ours, and the output name is changed so a running application is never overwritten.
$linkLine = (& ninja -C $build -t commands ui/akseq-qt.exe | Select-Object -Last 1).Trim()
if (-not $linkLine) { throw "could not read the application's link command from $build" }
$relObj = '..\scratch\render_pane.obj'
# The replacement is a LITERAL path: escaping it here would put the escape backslashes into the command.
$linkLine = $linkLine -replace 'ui\\CMakeFiles\\akseq-qt\.dir\\main\.cpp\.obj', $relObj
$linkLine = $linkLine -replace '/out:ui\\akseq-qt\.exe', '/out:..\scratch\render_pane.exe'
$linkLine = $linkLine -replace '/implib:ui\\akseq-qt\.lib', '/implib:..\scratch\render_pane.lib'
$linkLine = $linkLine -replace '/pdb:ui\\akseq-qt\.pdb', '/pdb:..\scratch\render_pane.pdb'

Push-Location $build
try {
  & cmd /c $linkLine
  if ($LASTEXITCODE -ne 0) { throw "could not link render_pane.exe against the application's objects" }
} finally {
  Pop-Location
}

$outPath = if ([System.IO.Path]::IsPathRooted($Out)) { $Out } else { Join-Path $repo $Out }
New-Item -ItemType Directory -Force -Path (Split-Path -Parent $outPath) | Out-Null

# Offscreen: this must never open a window on the user's desktop (AGENTS.md section 7).
$env:QT_QPA_PLATFORM = 'offscreen'
& $exe $Song $Track $Ppt $VZoom $ScrollY $outPath $SelectEvent $ScrollX $PressX $PressY
exit $LASTEXITCODE
