# package_dist.ps1 - build 8Cetra from the CURRENT tree and produce a self-contained,
# portable Windows folder + zip that a user can run with no Qt, no MSVC and no build tools.
#
# WHY THIS EXISTS. The repository ships source. A tester who is handed a checkout cannot run it:
# `akseq-qt.exe` in a build tree loads Qt6*.dll from C:\Qt\...\bin and the MSVC runtime from the
# system, so copying the exe alone produces "The code execution cannot proceed because Qt6Widgets.dll
# was not found." This script produces the thing that actually runs: the exe plus every DLL, plugin
# and runtime file it needs, in one folder, tested before it is zipped.
#
# WHAT IT DELIBERATELY DOES NOT SHIP. Third-party fixtures. FF7PSF/ and testdata/ are user-supplied
# copyrighted content and are gitignored (dossier D9); they are never copied into the package. The
# destination is the one given with -ZipOut, defaulting to dist/ beside the build tree.
#
# AUDIENCE. This is a DEVELOPMENT / TEST build, not a public release. It is unsigned, so Windows
# SmartScreen will warn on the zipped copy the first time; docs/06 OQ-3 records that the project
# licence is still open, which is also why nothing here claims to be a release.
#
# Usage:
#   pwsh -File tools/package_dist.ps1                       build, package, verify, zip
#   pwsh -File tools/package_dist.ps1 -NoZip                stop after the verified folder
#   pwsh -File tools/package_dist.ps1 -BuildDir build-ui    package an existing build tree

[CmdletBinding()]
param(
    # Build tree to take akseq-qt.exe from. Rebuilt from the current sources before packaging.
    [string]$BuildDir = 'build-release',
    # Output root. The package lands in <DistDir>\8Cetra, the zip beside it.
    [string]$DistDir  = 'dist',
    # Name of the packaged executable. The product name, so the tester sees "8Cetra" and not "akseq-qt".
    [string]$ExeName  = '8Cetra.exe',
    # Skip zipping; leave the verified folder only.
    [switch]$NoZip,
    # Skip the rebuild; package whatever exe is already in the build tree.
    [switch]$NoBuild
)

$ErrorActionPreference = 'Stop'

$repo     = $PSScriptRoot | Split-Path -Parent
$build    = Join-Path $repo $BuildDir
$qtPrefix = 'C:/Qt/6.9.3/msvc2022_64'
$qtBin    = 'C:\Qt\6.9.3\msvc2022_64\bin'
$srcExe   = Join-Path $build 'ui\akseq-qt.exe'
$pkg      = Join-Path $repo (Join-Path $DistDir '8Cetra')

function Step([string]$m) { Write-Host "`n=== $m" -ForegroundColor Cyan }
function Fail([string]$m) { Write-Host "package_dist: $m" -ForegroundColor Red; exit 1 }

# --- 1. toolchain + rebuild ---------------------------------------------------------------------
# The package must be built from the sources as they are NOW. Packaging a stale exe from a build tree
# is exactly the failure run-cetra.ps1 was written for (a day-old binary reported as "the fix is not
# in"). So this rebuilds unless explicitly told not to.
if (-not $NoBuild) {
    Step "Building $BuildDir from the current sources"
    . (Join-Path $repo 'tools\devshell.ps1') | Out-Null
    foreach ($tool in 'cl.exe', 'cmake.exe', 'ninja.exe') {
        if (-not (Get-Command $tool -ErrorAction SilentlyContinue)) {
            Fail "'$tool' is not on PATH after loading the dev shell - is the C++ workload installed?"
        }
    }

    $needConfigure = $true
    $ninjaFile = Join-Path $build 'build.ninja'
    if ((Test-Path (Join-Path $build 'CMakeCache.txt')) -and (Test-Path $ninjaFile) -and
        (Select-String -Path $ninjaFile -SimpleMatch 'akseq-qt' -Quiet)) {
        $needConfigure = $false
    }

    if ($needConfigure) {
        Write-Host "package_dist: configuring $BuildDir ..."
        & cmake -S $repo -B $build -G Ninja -DCMAKE_BUILD_TYPE=Release `
            "-DCMAKE_PREFIX_PATH=$qtPrefix" -DAKSEQ_FIXTURE_DIR=FF7PSF
        if ($LASTEXITCODE -ne 0) { Fail 'CONFIGURE FAILED' }
    }

    $log = Join-Path $build 'package-build.log'
    & ninja -C $build akseq-qt *> $log
    if ($LASTEXITCODE -ne 0) {
        Get-Content $log -Tail 30
        Fail "BUILD FAILED - see $log"
    }

    # The zero-warning bar is for ui/ only (AGENTS.md 5). Report any warning in ui/ as a failure of
    # this script rather than shipping it silently; core/ and test warnings are reported but not fatal.
    $uiWarnings = Select-String -Path $log -Pattern 'ui\\[^:]+\(\d+\): warning' -ErrorAction SilentlyContinue
    if ($uiWarnings) {
        $uiWarnings | ForEach-Object { Write-Host $_.Line -ForegroundColor Yellow }
        Fail 'warnings in ui/ - the bar is zero-warning there (AGENTS.md 5)'
    }
    Write-Host 'package_dist: build clean, zero warnings in ui/'
} else {
    Step "Skipping the rebuild (-NoBuild); using the exe already in $BuildDir"
}

if (-not (Test-Path -LiteralPath $srcExe)) { Fail "no executable at $srcExe" }

# --- 2. stamp the version ------------------------------------------------------------------------
# Recorded in the README rather than in PE version resources: the app has no version-resource step at
# all today, and inventing one here would put build metadata in a place nothing else maintains. The
# commit is what a bug report needs, and it is written where a tester will find it.
$gitSha   = (git -C $repo rev-parse HEAD 2>$null)
$gitShort = (git -C $repo rev-parse --short HEAD 2>$null)
$gitDirty = [bool](git -C $repo status --porcelain 2>$null)
$gitDate  = (git -C $repo log -1 --format=%cI 2>$null)
if (-not $gitSha) { $gitShort = 'unknown'; $gitDirty = $false }

# --- 3. stage the package ------------------------------------------------------------------------
Step "Staging $pkg"
if (Test-Path -LiteralPath $pkg) { Remove-Item -LiteralPath $pkg -Recurse -Force }
New-Item -ItemType Directory -Path $pkg -Force | Out-Null
Copy-Item -LiteralPath $srcExe -Destination (Join-Path $pkg $ExeName)

# --- 4. Qt runtime + plugins ---------------------------------------------------------------------
# windeployqt walks the exe's imports and copies the Qt DLLs and the plugin folders it needs
# (platforms/qwindows.dll is the one that cannot be omitted: without it the app aborts with
# "could not find or load the Qt platform plugin windows").
Step 'Deploying the Qt runtime (windeployqt)'
& (Join-Path $qtBin 'windeployqt.exe') --release --no-compiler-runtime --no-system-d3d-compiler `
    --no-opengl-sw --no-translations (Join-Path $pkg $ExeName) | Out-Null
if ($LASTEXITCODE -ne 0) { Fail 'windeployqt failed' }

# --no-translations is deliberate. windeployqt copies ~5.7 MB of Qt's own .qm files, and this
# application installs no QTranslator on any path (grep: ui/ mentions QTranslator only in comments
# explaining that a QObject::tr without one returns the source text). Its 8Cetra/Japanese strings
# come from locales/*.txt compiled into the binary by tools/locgen. Shipping Qt's catalogues would be
# 5.7 MB of files nothing loads.

# --- 5. MSVC runtime -----------------------------------------------------------------------------
# The exe imports MSVCP140.dll, VCRUNTIME140.dll and VCRUNTIME140_1.dll. A tester without the
# VC++ 2015-2022 redistributable gets "VCRUNTIME140.dll was not found" before a window ever appears,
# so the three files go app-local. Taken from the VC redist folder, NOT from System32: System32 may
# carry a *newer* runtime than this toolset wants, and copying it would also be copying an OS file.
Step 'Copying the MSVC runtime app-local'
$crtDir = Get-ChildItem 'C:\Program Files\Microsoft Visual Studio\18\Community\VC\Redist\MSVC' -Directory -ErrorAction SilentlyContinue |
    Where-Object { $_.Name -match '^\d+\.' } | Sort-Object Name -Descending | Select-Object -First 1
if (-not $crtDir) { Fail 'no VC redist folder found; cannot ship the MSVC runtime' }
$crtSrc = Join-Path $crtDir.FullName 'x64\Microsoft.VC145.CRT'
if (-not (Test-Path -LiteralPath $crtSrc)) { Fail "no x64 CRT folder at $crtSrc" }
foreach ($dll in 'msvcp140.dll', 'vcruntime140.dll', 'vcruntime140_1.dll') {
    $from = Join-Path $crtSrc $dll
    if (-not (Test-Path -LiteralPath $from)) { Fail "$dll is missing from $crtSrc" }
    Copy-Item -LiteralPath $from -Destination (Join-Path $pkg $dll)
    Write-Host ("  {0}  ({1:N0} bytes)" -f $dll, (Get-Item -LiteralPath $from).Length)
}

# --- 6. README -----------------------------------------------------------------------------------
Step 'Writing README-FIRST.txt'
$builtLocal = (Get-Date).ToString('yyyy-MM-dd HH:mm')
$dirtyNote = if ($gitDirty) { " (plus uncommitted changes in the working tree)" } else { '' }
$readme = @"
8Cetra - test build
===================

RUN IT
  Double-click  $ExeName  in this folder.

FIRST LAUNCH MAY PROMPT
  Windows SmartScreen is likely to say "Windows protected your PC" the first time, because this
  build is unsigned: it comes straight from the build machine and carries no code-signing
  certificate. Choose "More info" -> "Run anyway". This happens once per extracted copy.

  Do not run $ExeName from inside the .zip. Extract the whole folder first - the program needs the
  Qt6*.dll files and the platforms\ folder that sit beside it.

WHAT THIS BUILD IS
  Built   $builtLocal
  Commit  $gitShort$dirtyNote
  Commit date  $gitDate
  Tree    $gitSha

  This is a DEVELOPMENT / TEST build for trying the application, not a public release. The project
  licence is still open (docs/06, OQ-3), which is one reason nothing here is labelled as a release.

WHAT IT READS
  8Cetra opens PSF / miniPSF song sets and AKAO banks. It ships with NO songs: the FF7 fixture set is
  third-party copyrighted content and is not redistributable, so bring your own .psf / .minipsf files
  and open them with File > Open, or pass a folder:

      $ExeName --folder "D:\path\to\your\psf-set"

  In the source tree the app falls back to a sibling FF7PSF\ folder when no folder was ever chosen;
  there is none here, so the sidebar starts empty and the first thing to do is open a folder.

WHAT IS IN THE BOX
  $ExeName        the application
  Qt6*.dll            the Qt 6.9.3 runtime it links against
  msvcp140.dll        the MSVC C++ runtime, shipped app-local so no Visual C++ install is needed
  vcruntime140*.dll
  platforms\          qwindows.dll - the Windows platform plugin; without it the app cannot start
  styles\  imageformats\  iconengines\  generic\  tls\
                      Qt plugins (window style, PNG/JPEG/SVG images, SVG icons)
  third-party\        Qt 6.9.3 and Qt Creator notices

TROUBLESHOOTING
  "Qt platform plugin could not be initialized"
      A file is missing from this folder. Re-extract the whole archive; do not copy the exe alone.
  "VCRUNTIME140.dll was not found"
      Same cause - vcruntime140.dll should be sitting next to $ExeName.
  Nothing plays
      This build uses WASAPI. If no audio device is present, the editor still works and stays silent.
  Reporting a bug
      Quote the Commit line above; it identifies the exact source this binary was built from.
"@
Set-Content -LiteralPath (Join-Path $pkg 'README-FIRST.txt') -Value $readme -Encoding UTF8

# --- 7. third-party notices ----------------------------------------------------------------------
Step 'Copying third-party notices'
$tpDir = Join-Path $pkg 'third-party'
New-Item -ItemType Directory -Path $tpDir -Force | Out-Null
# Qt's licence text is REQUIRED to travel with a deployed Qt (LGPLv3). windeployqt does not copy it.
foreach ($candidate in 'C:\Qt\6.9.3\msvc2022_64\LICENSES') {
    if (Test-Path -LiteralPath $candidate) {
        Copy-Item -LiteralPath $candidate -Destination (Join-Path $tpDir 'Qt-LICENSES') -Recurse
        break
    }
}
if (Test-Path -LiteralPath (Join-Path $repo 'LICENSE')) {
    Copy-Item -LiteralPath (Join-Path $repo 'LICENSE') -Destination (Join-Path $tpDir '8Cetra-LICENSE')
}
$notice = @"
Third-party components in this folder
=====================================
Qt 6.9.3 (Qt6Core.dll, Qt6Gui.dll, Qt6Widgets.dll, Qt6Network.dll, Qt6Svg.dll and the plugin
folders platforms\, styles\, imageformats\, iconengines\, generic\, tls\) - The Qt Company,
LGPLv3. Licence texts are in Qt-LICENSES\. Qt is used as an unmodified dynamically linked library,
which is what the LGPL permits; the DLLs above can be replaced with a compatible build of Qt.
Microsoft Visual C++ runtime (msvcp140.dll, vcruntime140.dll, vcruntime140_1.dll) - Microsoft,
distributable under the Visual Studio licence terms.
zlib - linked statically into $ExeName (Jean-loup Gailly and Mark Adler, zlib licence).
"@
Set-Content -LiteralPath (Join-Path $tpDir 'NOTICE.txt') -Value $notice -Encoding UTF8

# --- 8. verify the staged folder RUNS BEFORE IT IS ZIPPED ----------------------------------------
# A package is not "done" because the files are there. This launches the staged exe from a copy in a
# temporary directory with a PATH that does NOT contain Qt and with no build tree nearby, takes a
# screenshot, and requires the process to exit 0 - i.e. it proves the folder is self-contained.
Step 'Verifying the package in isolation (clean PATH, no Qt, outside the repo)'
$verify = Join-Path $env:TEMP ("8cetra-verify-" + [guid]::NewGuid().ToString('N').Substring(0, 8))
New-Item -ItemType Directory -Path $verify -Force | Out-Null
Copy-Item -LiteralPath $pkg -Destination (Join-Path $verify '8Cetra') -Recurse
$verifyExe = Join-Path $verify '8Cetra' $ExeName
$shot      = Join-Path $verify 'shot.png'

# Start from a PATH stripped of every Qt and Visual Studio entry, so a DLL picked up from the build
# environment cannot make a broken package look healthy.
$cleanPath = ($env:PATH -split ';' | Where-Object {
    $_ -and $_ -notmatch '\\Qt\\' -and $_ -notmatch 'Visual Studio' -and $_ -notmatch '\\\\CMake\\\\'
}) -join ';'

$psi = [System.Diagnostics.ProcessStartInfo]::new()
$psi.FileName        = $verifyExe
$psi.Arguments       = "--screenshot `"$shot`" --exit-after 3000"
$psi.WorkingDirectory = (Join-Path $verify '8Cetra')
$psi.UseShellExecute = $false
$psi.EnvironmentVariables['PATH'] = $cleanPath
$proc = [System.Diagnostics.Process]::Start($psi)
if (-not $proc.WaitForExit(90000)) { $proc.Kill(); Fail 'the packaged application did not exit within 90s' }
Write-Host "  exit code: $($proc.ExitCode)"
if ($proc.ExitCode -ne 0) { Fail "the packaged application exited $($proc.ExitCode) - the folder is not self-contained" }
if (-not (Test-Path -LiteralPath $shot)) { Fail 'the packaged application produced no screenshot - it started but never painted' }
$shotInfo = Get-Item -LiteralPath $shot
Write-Host ("  screenshot: {0:N0} bytes" -f $shotInfo.Length)
if ($shotInfo.Length -lt 20000) { Fail "the screenshot is only $($shotInfo.Length) bytes - the window is probably blank" }

# --- 9. summary + zip ----------------------------------------------------------------------------
Step 'Package summary'
$files = Get-ChildItem -LiteralPath $pkg -Recurse -File
$total = ($files | Measure-Object -Property Length -Sum).Sum
Write-Host ("  {0} files, {1:N1} MB" -f $files.Count, ($total / 1MB))
$files | Where-Object { $_.Extension -eq '.exe' } | ForEach-Object { Write-Host "  exe: $($_.Name)" }

if (-not $NoZip) {
    $zip = Join-Path $repo (Join-Path $DistDir ("8Cetra-" + $gitShort + "-win64.zip"))
    if (Test-Path -LiteralPath $zip) { Remove-Item -LiteralPath $zip -Force }
    Step "Zipping -> $zip"
    # A folder is nested in the archive so extracting it does not scatter 60 files across Downloads.
    Compress-Archive -Path $pkg -DestinationPath $zip -CompressionLevel Optimal
    $zipInfo = Get-Item -LiteralPath $zip
    $hash = (Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash
    Write-Host ("  {0:N1} MB" -f ($zipInfo.Length / 1MB))
    Write-Host "  SHA256 $hash"
    Set-Content -LiteralPath ($zip + '.sha256') -Value "$hash  $($zipInfo.Name)" -Encoding ASCII
    # Compare against the staged folder: a truncated zip is a real failure mode for a tester.
    $entries = ([System.IO.Compression.ZipFile]::OpenRead($zip)).Entries.Count
    Write-Host "  $entries entries"
    if ($entries -lt $files.Count) { Fail "the zip holds $entries entries but the folder has $($files.Count) files" }
} else {
    Write-Host '  -NoZip: folder only.'
}

Remove-Item -LiteralPath $verify -Recurse -Force -ErrorAction SilentlyContinue
Write-Host "`npackage_dist: OK - $pkg" -ForegroundColor Green
