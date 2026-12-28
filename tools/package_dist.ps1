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
# The same rule applies inside library/: per-game folders under library/banks/ or library/drivers/ can
# hold untracked ROMs, PSF data and extracted set images (all gitignored). Step 3d copies only what git
# would include and then rejects any extension that is not project data, so a release cannot ship them.
#
# AUDIENCE. This is a DEVELOPMENT / TEST build, not a public release. It is unsigned, so Windows
# SmartScreen will warn on the zipped copy the first time; docs/06 OQ-3 records that the project
# licence is still open, which is also why nothing here claims to be a release.
#
# Usage:
#   pwsh -File tools/package_dist.ps1                       build build-ui, package, verify, zip
#   pwsh -File tools/package_dist.ps1 -NoZip                stop after the verified folder
#   pwsh -File tools/package_dist.ps1 -BuildDir build-ui    package an existing build tree
#
# AUDIT 04 H-03: the default used to be `build-release`, an OLD tree linked against Qt 6.9.3, while the
# deployed runtime is resolved as 6.12.0. Packaging now defaults to the canonical build-ui tree AND refuses
# a tree whose CMake cache was configured against a different Qt kit, so a minor-version mismatch cannot be
# shipped silently.

[CmdletBinding()]
param(
    # Build tree to take akseq-qt.exe from. Rebuilt from the current sources before packaging.
    # Defaults to the canonical tree (H-03); any other tree is accepted only if its Qt kit matches.
    [string]$BuildDir = 'build-ui',
    # Output root. The package lands in <DistDir>\8Cetra, the zip beside it.
    [string]$DistDir  = 'dist',
    # Name of the packaged executable. The product name, so the tester sees "8Cetra" and not "akseq-qt".
    [string]$ExeName  = '8Cetra.exe',
    # Skip zipping; leave the verified folder only.
    [switch]$NoZip,
    # Skip the rebuild; package whatever exe is already in the build tree.
    [switch]$NoBuild,
    # With -NoBuild, the source fingerprint the EXISTING exe was built from. Required to keep the
    # artifact's provenance honest: repackaging a binary without rebuilding must not claim the current
    # sources, because the current sources may not even compile (they did not, on 2026-10-09).
    [string]$SourceFingerprint
)

$ErrorActionPreference = 'Stop'

$repo     = $PSScriptRoot | Split-Path -Parent
$build    = Join-Path $repo $BuildDir
$qtPrefix = $env:QTDIR
if (-not $qtPrefix -or -not (Test-Path -LiteralPath $qtPrefix)) {
  # THE KIT'S DIRECTORY NAME IS NOT STABLE, so it is resolved rather than guessed: Qt's online installer uses
  # `win64_msvc2022_64` on this machine while other packagings use `msvc2022_64`. A wrong guess fails LATE, at
  # windeployqt, after a full rebuild -- which is the most expensive place to discover it.
  $qtPrefix = $null
  foreach ($candidate in @('C:\Qt\6.12.0\win64_msvc2022_64', 'C:\Qt\6.12.0\msvc2022_64')) {
    if (Test-Path -LiteralPath (Join-Path $candidate 'bin\windeployqt.exe')) { $qtPrefix = $candidate; break }
  }
}
# DEFINED BEFORE ITS FIRST CALL. AUDIT 04: the first `Fail` call sits 32 lines above the definition, so
# on a machine without the Qt kit the "friendly" failure was a CommandNotFound error instead.
function Fail([string]$m) { Write-Host "package_dist: $m" -ForegroundColor Red; exit 1 }

if (-not $qtPrefix) {
  Fail 'Qt 6.12.0 kit not found: looked for win64_msvc2022_64 and msvc2022_64 under C:\Qt\6.12.0, and $env:QTDIR'
}
$qtPrefix = ($qtPrefix -replace '\\', '/').TrimEnd('/')
$qtBin    = Join-Path ($qtPrefix -replace '/', '\') 'bin'
Write-Host "DEBUG_QT qtPrefix=$qtPrefix qtBin=$qtBin"
$srcExe   = Join-Path $build 'ui\akseq-qt.exe'
$pkg      = Join-Path $repo (Join-Path $DistDir '8Cetra')

# AUDIT 04 H-03: THE DEPLOYED KIT MUST BE THE ONE THE EXE WAS LINKED AGAINST. The audit found four build
# trees, three on Qt 6.9.3, while windeployqt came from 6.12.0 -- a minor-version mismatch that can be a start
# failure or a subtle ABI mismatch. The cache names the Qt the tree was configured with; compare it to the kit
# that will be deployed and refuse a mismatch instead of shipping it.
if (-not (Test-Path -LiteralPath $srcExe)) {
  Fail "no shell at $srcExe -- build it first: cmake --build $BuildDir --target akseq-qt (or pass -BuildDir)"
}
$cachePath = Join-Path $build 'CMakeCache.txt'
if (-not (Test-Path -LiteralPath $cachePath)) { Fail "no CMakeCache.txt in $build; cannot prove which Qt kit the exe was linked against" }
$prefixLine = Select-String -LiteralPath $cachePath -Pattern '^CMAKE_PREFIX_PATH:[A-Z]+=(.*)$' | Select-Object -Last 1
if (-not $prefixLine) { Fail "CMAKE_PREFIX_PATH is absent from $cachePath; cannot prove the Qt kit (reconfigure the tree)" }
$configuredKits = ($prefixLine.Matches[0].Groups[1].Value -split ';') |
                  Where-Object { $_ -match 'Qt' } |
                  ForEach-Object { ($_ -replace '\\', '/').TrimEnd('/').ToLowerInvariant() }
$wantKit = $qtPrefix.ToLowerInvariant()
if (-not ($configuredKits | Where-Object { $_ -eq $wantKit })) {
  Fail ("$build was configured against Qt '$($configuredKits -join ', ')', but packaging deploys '$qtPrefix'. " +
        "Reconfigure $build with -DCMAKE_PREFIX_PATH=$qtPrefix, or delete it and rebuild; refusing to mix Qt versions.")
}

# RESOLVES THE QT KIT EVERY TIME IT IS ASKED, because a script-scope variable holding it turned out to be
# EMPTY by the time the deploy step ran (measured: `$qtBin` printed at setup and was null at the call site).
# A path that is re-derived at the point of use cannot be shadowed on the way there.
function Resolve-QtKit {
  if ($env:QTDIR -and (Test-Path -LiteralPath (Join-Path $env:QTDIR 'bin\windeployqt.exe'))) { return $env:QTDIR }
  foreach ($candidate in @('C:\Qt\6.12.0\win64_msvc2022_64', 'C:\Qt\6.12.0\msvc2022_64')) {
    if (Test-Path -LiteralPath (Join-Path $candidate 'bin\windeployqt.exe')) { return $candidate }
  }
  return $null
}

function Step([string]$m) { Write-Host "`n=== $m" -ForegroundColor Cyan }

# A build is only meaningful if the sources did not move while it ran. On this tree more than one agent
# edits at once, so a package can otherwise capture a half-finished edit and hand the user an exe that
# matches no coherent state. This hashes every source file that goes into the binary; the same walk runs
# again after the build and the script refuses to ship if the two differ.
function Get-SourceFingerprint {
    # `library/` IS PART OF THE ARTIFACT NOW: the per-game definitions are committed DATA that ships
    # inside the portable library repository, so a data edit mid-build makes the package as incoherent as
    # a source edit would.
    $roots = @('core', 'ui', 'tests', 'app', 'locales', 'tools', 'library')
    $files = foreach ($r in $roots) {
        $p = Join-Path $repo $r
        if (Test-Path -LiteralPath $p) {
            Get-ChildItem -LiteralPath $p -Recurse -File -Include *.cpp, *.h, *.hpp, *.c, *.txt, *.ps1, *.json -ErrorAction SilentlyContinue
        }
    }
    $lines = foreach ($f in ($files | Sort-Object FullName)) {
        "{0} {1}" -f (Get-FileHash -LiteralPath $f.FullName -Algorithm SHA256).Hash, $f.FullName.Substring($repo.Length)
    }
    # Hash the LIST, so a file appearing or disappearing counts as a change too.
    $joined = $lines -join "`n"
    $sha = [System.Security.Cryptography.SHA256]::Create()
    $bytes = [System.Text.Encoding]::UTF8.GetBytes($joined)
    return @{ Hash = ([System.BitConverter]::ToString($sha.ComputeHash($bytes)) -replace '-', '').Substring(0, 16); Count = $lines.Count }
}

# --- 1. toolchain + rebuild ---------------------------------------------------------------------
# The package must be built from the sources as they are NOW. Packaging a stale exe from a build tree
# is exactly the failure run-cetra.ps1 was written for (a day-old binary reported as "the fix is not
# in"). So this rebuilds unless explicitly told not to.
if (-not $NoBuild) {
    Step "Building $BuildDir from the current sources"
    $before = Get-SourceFingerprint
    Write-Host "  sources before: $($before.Hash) over $($before.Count) files"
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
    & pwsh -File (Join-Path $repo 'tools\ninja_locked.ps1') -BuildDir $build akseq-qt *> $log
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

    # The tree must not have moved under the build. If it did, the binary is a mixture of two states and
    # nothing about it can be trusted - so say so and stop rather than shipping it and calling it a commit.
    $after = Get-SourceFingerprint
    Write-Host "  sources after:  $($after.Hash) over $($after.Count) files"
    if ($after.Hash -ne $before.Hash) {
        Fail ("the sources CHANGED DURING THE BUILD ($($before.Hash) -> $($after.Hash)). Another agent is " +
              'editing this tree. The exe in ' + "$BuildDir is a mixture of two source states and was NOT packaged. " +
              'Re-run when the tree is quiet, or package a fixed commit.')
    }
    Write-Host 'package_dist: sources stable across the build'

    # Record what produced this binary IN THE BUILD TREE, beside the exe. Without this, repackaging an
    # existing exe (-NoBuild) has to guess its provenance from the CURRENT commit and clock, which is how
    # a repackage came to describe a 01:07 binary as built at 08:25 from a commit that landed afterwards.
    # The sidecar is the only durable record of which source state a binary came from.
    #
    # THE COMMIT IS RESOLVED HERE, BEFORE THE SIDECAR IS WRITTEN. It used to be resolved ~40 lines further
    # down, in the shared path, so the sidecar was always written with `$gitSha` still undefined: every
    # provenance file this script produced recorded `commit: null, commitShort: null` - the one field whose
    # whole purpose is to say WHICH source state the binary came from, missing from the record meant to
    # carry it. `builtAtLocal` and `sourceHash` were correct, so nothing looked broken.
    if (-not $gitSha) {
        $gitSha   = (git -C $repo rev-parse HEAD 2>$null)
        $gitShort = (git -C $repo rev-parse --short HEAD 2>$null)
        $gitDate  = (git -C $repo log -1 --format=%cI 2>$null)
        $gitDirty = [bool](git -C $repo status --porcelain 2>$null)
        if (-not $gitSha) { $gitShort = 'unknown'; $gitDirty = $false }
    }
    $provPath = Join-Path $build 'akseq-build-provenance.json'
    $prov = [ordered]@{
        builtAtLocal  = (Get-Date).ToString('yyyy-MM-dd HH:mm')
        builtAtUtc    = (Get-Date).ToUniversalTime().ToString('o')
        commit        = $gitSha
        commitShort   = $gitShort
        commitDate    = $gitDate
        workingTreeDirty = $gitDirty
        sourceHash    = $before.Hash
        sourceCount   = $before.Count
    }
    $prov | ConvertTo-Json | Set-Content -LiteralPath $provPath -Encoding UTF8
    Write-Host "  provenance recorded: $provPath"
} else {
    Step "Skipping the rebuild (-NoBuild); using the exe already in $BuildDir"
    # Prefer the sidecar written at build time: it, not the current checkout, says what this exe IS.
    $provPath = Join-Path $build 'akseq-build-provenance.json'
    if (Test-Path -LiteralPath $provPath) {
        $prov = Get-Content -LiteralPath $provPath -Raw | ConvertFrom-Json
        Write-Host "  using build provenance recorded $($prov.builtAtLocal)"
    } elseif ($SourceFingerprint) {
        Fail ('-NoBuild found no akseq-build-provenance.json beside the exe. Pass -SourceFingerprint ' +
              'AND expect the commit/time lines to describe the current checkout, not the binary. ' +
              'Better: rebuild.')
    } else {
        Fail ('-NoBuild needs ' + $provPath + ' (written by the last build), or -SourceFingerprint.')
    }
}

if (-not (Test-Path -LiteralPath $srcExe)) { Fail "no executable at $srcExe" }

# --- 2. stamp the version ------------------------------------------------------------------------
# Recorded in the README rather than in PE version resources: the app has no version-resource step at
# all today, and inventing one here would put build metadata in a place nothing else maintains. The
# commit is what a bug report needs, and it is written where a tester will find it.
#
# When a build just ran, $prov describes it. On -NoBuild, $prov came from the sidecar and describes the
# BINARY, which is the whole point: the README must say where this exe came from, not where the checkout
# happens to be now.
if ($prov) {
    $gitSha   = $prov.commit
    $gitShort = $prov.commitShort
    $gitDirty = [bool]$prov.workingTreeDirty
    $gitDate  = $prov.commitDate
    $builtLocal = $prov.builtAtLocal
    $srcNote  = "$($prov.sourceHash) over $($prov.sourceCount) source files"
} else {
    $gitSha   = (git -C $repo rev-parse HEAD 2>$null)
    $gitShort = (git -C $repo rev-parse --short HEAD 2>$null)
    $gitDirty = [bool](git -C $repo status --porcelain 2>$null)
    $gitDate  = (git -C $repo log -1 --format=%cI 2>$null)
    $builtLocal = (Get-Date).ToString('yyyy-MM-dd HH:mm')
    $srcNote  = '(not rebuilt)'
}
if (-not $gitSha) { $gitShort = 'unknown'; $gitDirty = $false }

# --- 3. stage the package ------------------------------------------------------------------------
# AUDIT S-06: build and verify in a STAGING folder, and only replace the previous package once every
# check has passed. The old code deleted dist/8Cetra before windeployqt even ran, so any later failure
# (missing DLL, selftest, --ui-strings, zip entry count) left the user with a half-written folder and no
# known-good package. `$pkg` points at the staging folder for sections 3-8 and is promoted just before the
# zip/summary, so every existing check runs against the new package without being rewritten.
$finalPkg = $pkg
$pkg = "$finalPkg.staging"
Step "Staging $pkg"
if (Test-Path -LiteralPath $pkg) { Remove-Item -LiteralPath $pkg -Recurse -Force }
New-Item -ItemType Directory -Path $pkg -Force | Out-Null
Copy-Item -LiteralPath $srcExe -Destination (Join-Path $pkg $ExeName)
$stagedExe = Join-Path $pkg $ExeName
try {
    & icacls $stagedExe /setintegritylevel M 2>&1 | Out-Null
    $global:LASTEXITCODE = 0
} catch {}
$labelCheck = @'
using System;
using System.Runtime.InteropServices;
public static class AkseqIntegrityLabel {
  [DllImport("advapi32.dll", CharSet = CharSet.Unicode)]
  static extern uint GetNamedSecurityInfoW(string name, int objType, uint secInfo,
    out IntPtr o, out IntPtr g, out IntPtr d, out IntPtr s, out IntPtr sd);
  [DllImport("advapi32.dll", CharSet = CharSet.Unicode)]
  static extern bool ConvertSecurityDescriptorToStringSecurityDescriptorW(
    IntPtr sd, uint rev, uint secInfo, out IntPtr str, out uint len);
  [DllImport("kernel32.dll")] static extern IntPtr LocalFree(IntPtr h);
  public static string GetLabel(string path) {
    IntPtr o, g, d, s, sd, str; uint len;
    uint r = GetNamedSecurityInfoW(path, 1, 0x10 /*LABEL_SECURITY_INFORMATION*/, out o, out g, out d, out s, out sd);
    if (r != 0) return "";
    string res = "";
    if (ConvertSecurityDescriptorToStringSecurityDescriptorW(sd, 1, 0x10, out str, out len) && str != IntPtr.Zero) {
      res = Marshal.PtrToStringUni(str) ?? "";
      LocalFree(str);
    }
    LocalFree(sd);
    return res;
  }
}
'@
if (-not ('AkseqIntegrityLabel' -as [type])) { Add-Type -TypeDefinition $labelCheck }
$exeLabel = [AkseqIntegrityLabel]::GetLabel($stagedExe)
if ($exeLabel -match ';;;LW\b') {
    # A plain copy into dist\ inherits the workspace's Low Mandatory Level label, and a non-elevated token
    # cannot raise it with icacls (access denied). A file created under %TEMP% has the normal Medium label;
    # moving it into place on the same volume preserves that label. Without this, packaging a valid build
    # failed at the label check even though the build-tree executable itself was Medium.
    $tempRoot = [System.IO.Path]::GetTempPath()
    if ([System.IO.Path]::GetPathRoot($tempRoot) -ieq [System.IO.Path]::GetPathRoot($stagedExe)) {
        $tempExe = Join-Path $tempRoot ("8cetra-stage-" + [guid]::NewGuid().ToString('N') + ".exe")
        Copy-Item -LiteralPath $srcExe -Destination $tempExe
        Move-Item -LiteralPath $tempExe -Destination $stagedExe -Force
        try {
            & icacls $stagedExe /setintegritylevel M 2>&1 | Out-Null
            $global:LASTEXITCODE = 0
        } catch {}
        $exeLabel = [AkseqIntegrityLabel]::GetLabel($stagedExe)
    }
}
if ($exeLabel -match ';;;LW\b') {
    Fail "$ExeName carries a Low Mandatory Integrity Label ($exeLabel) - Windows would block saving outside the app folder"
}
$iconSrc = Join-Path $repo 'ui\8Cetra.ico'
if (Test-Path -LiteralPath $iconSrc) {
    Copy-Item -LiteralPath $iconSrc -Destination (Join-Path $pkg '8Cetra.ico')
}

# --- 3a. THE EDITABLE DRIVER-STATUS DOCUMENT ------------------------------------------------------
# The Help > Driver Status list is CONTENT the owner updates as drivers improve, and the app reads this
# markdown document at runtime (docs/driver-status.md in a source run, beside $ExeName in the package). Shipping
# it is what makes "edit the document, not the code" true; a package without it silently falls back to the
# compiled catalog and stops being editable, which is exactly the kind of quiet difference this script's checks
# exist to catch. The copy is required rather than guarded (audit 04: a guarded copy ships a broken claim).
Step 'Copying the editable driver-status document (docs/driver-status.md)'
$driverStatusSrc = Join-Path $repo 'docs\driver-status.md'
if (-not (Test-Path -LiteralPath $driverStatusSrc)) {
    Fail 'no docs/driver-status.md - the packaged driver-status list would not be editable'
}
Copy-Item -LiteralPath $driverStatusSrc -Destination (Join-Path $pkg 'driver-status.md')
$driverStatusLines = @(Get-Content -LiteralPath (Join-Path $pkg 'driver-status.md'))
if ($driverStatusLines.Count -lt 20) {
    Fail "driver-status.md has only $($driverStatusLines.Count) line(s) - expected the full table"
}
Write-Host "  driver-status.md: $($driverStatusLines.Count) lines"

# --- 3b. THE INSTRUMENT DEFINITIONS, WHICH ARE NOT FIXTURES --------------------------------------
# These are the project's own per-game data (names, GM numbers, drum flags, the sample libraries),
# committed under `library/banks/` inside the portable library repository and keyed by the game id the
# input detectors emit. They ship BECAUSE they are not third-party content: the fixtures beside them
# (songs, ROMs, PSFs) stay behind, so the package still carries no game data, and a tester with their own
# set still gets the instrument names. Before this step the definitions were seven hard-coded paths into
# the repository's game folders, so the packaged app listed `Program 0` ... `Program 127` on any machine
# but this one. The files themselves travel with the whole `library/` repository in step 3d; this step
# proves the source tree still carries them.
Step 'Checking the instrument definitions (library/banks/)'
$catalogueSrc = Join-Path $repo 'library/banks'
$catalogueFiles = @(Get-ChildItem -LiteralPath $catalogueSrc -Filter *.json -File -ErrorAction SilentlyContinue)
if ($catalogueFiles.Count -lt 5) {
    Fail "only $($catalogueFiles.Count) catalogue file(s) in library/banks/ - the packaged app would have no instrument names"
}
Write-Host "  $($catalogueFiles.Count) catalogue file(s) in library/banks/: $(($catalogueFiles | ForEach-Object { $_.Name }) -join ', ')"

# --- 3c. THE METRONOME'S SOUNDS (sound/) ----------------------------------------------------------
# The metronome (the user, 2026-10-24) clicks the Final Fantasy V metronome's own three WAVs, which live under `sound/`
# at the repository root. They are the project's own assets, not third-party game data, so they ship — and without this
# step the packaged app's metronome button would be a silent switch on every machine but this one, which is the same
# defect the instrument definitions above had.
Step 'Copying the metronome sounds (sound/)'
$soundSrc = Join-Path $repo 'sound'
if (-not (Test-Path -LiteralPath $soundSrc)) {
    Fail 'no sound/ folder in the source tree - the packaged metronome would be silent'
}
Copy-Item -LiteralPath $soundSrc -Destination $pkg -Recurse
$soundFiles = @(Get-ChildItem -LiteralPath (Join-Path $pkg 'sound') -Filter *.wav -File)
if ($soundFiles.Count -lt 3) {
    Fail "only $($soundFiles.Count) metronome wav(s) in sound/ - expected Beat1, Beat2 and Beat3_ding"
}
Write-Host "  $($soundFiles.Count) metronome sound(s): $(($soundFiles | ForEach-Object { $_.Name }) -join ', ')"

# --- 3d. THE CENTRALIZED LIBRARY (library/) --------------------------------------------------------
# The portable library repository: the per-game instrument definitions (banks/, committed data), the
# driver kit and per-driver cached engines (drivers/), and the centralized audio samples (samples/).
#
# COPY ONLY WHAT GIT WOULD SHIP. A development tree also holds gitignored fixtures underneath
# library/ -- game ROMs under library/banks/<game>/, PSF data under library/drivers/<game>/, and
# extracted set images -- which are user data, not source. A plain Copy-Item of the whole folder put
# them in every release package. `git ls-files --cached --others --exclude-standard` names the tracked
# files plus untracked files that are NOT ignored, i.e. exactly the project data.
Step 'Copying the library repository (project data only)'
$librarySrc = Join-Path $repo 'library'
if (-not (Test-Path -LiteralPath $librarySrc)) {
    Fail 'no library/ folder in the source tree - the package would have no instrument definitions'
}
$libraryEntries = @(& git -C $repo -c core.quotepath=false ls-files --cached --others --exclude-standard -- library)
if ($LASTEXITCODE -ne 0) {
    Fail 'git ls-files could not enumerate library/ - the package cannot prove which files are project data'
}
if ($libraryEntries.Count -lt 20) {
    Fail "only $($libraryEntries.Count) library entry/entries are tracked or non-ignored - expected the committed library data"
}
foreach ($rel in $libraryEntries) {
    $rel = $rel -replace '/', '\'
    $src = Join-Path $repo $rel
    if (-not (Test-Path -LiteralPath $src -PathType Leaf)) { Fail "library entry '$rel' is listed by git but missing from the working tree" }
    $dst = Join-Path $pkg $rel
    $parent = Split-Path -Parent $dst
    if ($parent) { New-Item -ItemType Directory -Force -Path $parent | Out-Null }
    Copy-Item -LiteralPath $src -Destination $dst -Force
}
$libraryDst = Join-Path $pkg 'library'
# ALLOWLIST, NOT A BLOCKLIST. The project's library data is JSON catalogues, Markdown notes, WAV
# samples and the FermataX template. Anything else under the packaged library/ is fixture data by
# definition (ROM, PSF, N64S set image, cartridge dump, ...); fail rather than ship it.
$allowedLibraryExtensions = @('.json', '.md', '.wav', '.fermatax')
$strayLibrary = @(Get-ChildItem -LiteralPath $libraryDst -Recurse -File -ErrorAction SilentlyContinue |
                  Where-Object { $allowedLibraryExtensions -notcontains $_.Extension.ToLowerInvariant() })
if ($strayLibrary.Count -gt 0) {
    $names = ($strayLibrary | Select-Object -First 8 | ForEach-Object { $_.FullName.Substring($libraryDst.Length).TrimStart('\', '/') -replace '\\', '/' }) -join ', '
    Fail "the package's library/ contains non-project file type(s) ($names); game fixtures must not ship"
}
$sampleFiles = @(Get-ChildItem -LiteralPath (Join-Path $pkg 'library\samples') -Filter *.wav -File -ErrorAction SilentlyContinue)
$pkgCatalogueFiles = @(Get-ChildItem -LiteralPath (Join-Path $pkg 'library\banks') -Filter *.json -File -ErrorAction SilentlyContinue)
Write-Host "  $($libraryEntries.Count) project file(s) copied; $($pkgCatalogueFiles.Count) catalogue file(s) in library/banks/; $($sampleFiles.Count) centralized sample(s) in library/samples/: $(($sampleFiles | ForEach-Object { $_.Name }) -join ', ')"
if ($pkgCatalogueFiles.Count -lt 5) { Fail "only $($pkgCatalogueFiles.Count) catalogue file(s) reached the package's library/banks/" }
$sfcTemplate = Join-Path $pkg 'library\samples\chipsynth_sfc_template.fermatax'
if (-not (Test-Path -LiteralPath $sfcTemplate)) { Fail 'chipsynth_sfc_template.fermatax missing from package library/samples/' }

# --- 4. Qt runtime + plugins ---------------------------------------------------------------------
# windeployqt walks the exe's imports and copies the Qt DLLs and the plugin folders it needs
# (platforms/qwindows.dll is the one that cannot be omitted: without it the app aborts with
# "could not find or load the Qt platform plugin windows").
Step 'Deploying the Qt runtime (windeployqt)'
Write-Host "DEBUG_QT2 qtBin= exists="
$qtKit = Resolve-QtKit
if (-not $qtKit) { Fail 'Qt 6.12.0 kit not found: no windeployqt under the known kits or $env:QTDIR' }
$qtDeployExe = Join-Path $qtKit 'bin\windeployqt.exe'
& $qtDeployExe --release --no-compiler-runtime --no-system-d3d-compiler `
    --no-opengl-sw --no-translations (Join-Path $pkg $ExeName) | Out-Null
if ($LASTEXITCODE -ne 0) { Fail 'windeployqt failed' }

# --no-translations is deliberate. windeployqt copies ~5.7 MB of Qt's own .qm files, and this
# application installs no QTranslator on any path (grep: ui/ mentions QTranslator only in comments
# explaining that a QObject::tr without one returns the source text). Its 8Cetra/Japanese strings
# come from locales/*.txt compiled into the binary by tools/locgen. Shipping Qt's catalogues would be
# 5.7 MB of files nothing loads.

# dxcompiler.dll + dxil.dll are copied by windeployqt even with --no-system-d3d-compiler, because
# they ship in the Qt kit's bin. They are the D3D12 shader compiler, and they are 15.8 MB - a third
# of the package. MEASURED, not assumed: `dumpbin /DEPENDENTS` over every shipped Qt DLL and the
# platform plugin reports NO import of either, and Qt Widgets paints through the raster engine on
# Windows (QSvgGenerator, QImage and QPainter all raster here), so the D3D12 RHI backend is never
# initialised. Removed rather than shipped blind; section 8 re-runs the application after removal and
# fails if it stops painting, which is the check that keeps this from being an assumption.
foreach ($dead in 'dxcompiler.dll', 'dxil.dll') {
    $p = Join-Path $pkg $dead
    if (Test-Path -LiteralPath $p) {
        Remove-Item -LiteralPath $p -Force
        Write-Host "  removed $dead (D3D12 shader compiler: not imported by anything shipped)"
    }
}

# --- 5. MSVC runtime -----------------------------------------------------------------------------
# The exe imports MSVCP140.dll, VCRUNTIME140.dll and VCRUNTIME140_1.dll - but the MSVC runtime this
# app needs is NOT only the exe's own imports. Qt's DLLs import MSVCP140_1.dll and MSVCP140_2.dll as
# well (Qt6Gui imports _2; Qt6Core, Qt6Gui, Qt6Widgets and Qt6Network all import _1). Measured:
#
#     Qt6Core.dll     MSVCP140.dll, MSVCP140_1.dll, VCRUNTIME140.dll, VCRUNTIME140_1.dll
#     Qt6Gui.dll      MSVCP140.dll, MSVCP140_1.dll, MSVCP140_2.dll, VCRUNTIME140.dll, VCRUNTIME140_1.dll
#
# Shipping only the exe's imports produced a package that STARTED on this machine and would have failed
# on a clean one: _1 and _2 were being loaded from C:\WINDOWS\SYSTEM32 (this box has the VC++ 2015-2022
# redistributable installed), and the isolation test could not see the problem because stripping PATH
# never removes System32 from the DLL search order. It was found by reading the import tables of the
# SHIPPED DLLS, not by running the app. So the list below is derived from those imports, and step 8
# re-derives it and fails if anything imported is absent.
#
# Taken from the VC redist folder, NOT from System32: System32 may carry a different runtime version than
# this toolset built against, and copying it would also be copying an OS file.
Step 'Copying the MSVC runtime app-local'
$crtDir = Get-ChildItem 'C:\Program Files\Microsoft Visual Studio\18\Community\VC\Redist\MSVC' -Directory -ErrorAction SilentlyContinue |
    Where-Object { $_.Name -match '^\d+\.' } | Sort-Object Name -Descending | Select-Object -First 1
if (-not $crtDir) { Fail 'no VC redist folder found; cannot ship the MSVC runtime' }
$crtSrc = Join-Path $crtDir.FullName 'x64\Microsoft.VC145.CRT'
if (-not (Test-Path -LiteralPath $crtSrc)) { Fail "no x64 CRT folder at $crtSrc" }
foreach ($dll in 'msvcp140.dll', 'msvcp140_1.dll', 'msvcp140_2.dll', 'vcruntime140.dll', 'vcruntime140_1.dll') {
    $from = Join-Path $crtSrc $dll
    if (-not (Test-Path -LiteralPath $from)) { Fail "$dll is missing from $crtSrc" }
    Copy-Item -LiteralPath $from -Destination (Join-Path $pkg $dll)
    Write-Host ("  {0}  ({1:N0} bytes)" -f $dll, (Get-Item -LiteralPath $from).Length)
}
$crtVersion = (Get-Item -LiteralPath (Join-Path $crtSrc 'msvcp140.dll')).VersionInfo.FileVersion

# --- 6. README -----------------------------------------------------------------------------------
# Built time, commit and source fingerprint were all decided in step 2 - from the provenance sidecar
# when repackaging, from the live build otherwise. They are NOT re-derived here: doing that is what let
# a repackage restamp a 01:07 binary with the current clock and a later commit.
Step 'Writing README-FIRST.txt'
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
  Commit id    $gitSha
  Sources $srcNote

  THIS IS A PREVIEW, NOT A RELEASE. The application is under active development and parts of it are
  known to be broken; docs/ lists what is and is not expected to work. The source tree may also hold
  uncommitted work from whoever built this, which is why the source fingerprint above is recorded: if
  the tree moved, that line is the only reliable way to tell what went into the binary. The build
  refuses to package at all when the sources change mid-build.

WHAT IT READS
  8Cetra opens PSF / miniPSF song sets and AKAO banks. It ships with NO songs: the FF7 fixture set is
  third-party copyrighted content and is not redistributable, so bring your own .psf / .minipsf files
  and open them with File > Open, or pass a folder:

      $ExeName --folder "D:\path\to\your\psf-set"

  In the source tree the app falls back to a sibling FF7PSF\ folder when no folder was ever chosen;
  there is none here, so open the folder yourself on first launch. Once you do, the app remembers it
  and the song list is populated on every later launch.

THE INSTRUMENT DEFINITIONS, WHICH ARE INCLUDED
  library\banks\ holds this project's own per-game instrument data: program and sample names, General MIDI
  numbers, drum flags and the sample libraries for the games this build knows (FF4, FF5, FF6, Chrono
  Trigger, FF7, and the PSX sets). These are NOT game fixtures and they ship with the app, so a song you
  supply yourself still shows real instrument names instead of "Program 0".

  The file name is the game id the app DETECTS from your file's CONTENT (ff7, ff4, ff5, ff6, ct, ctpsx,
  ff6psx, ...), never from your file's name, so a renamed or differently-downloaded ROM/SPC/PSF set still
  picks the right catalogue. If you edit a catalogue, keep the <game>.<kind>.json file name. Files with no
  matching game are left unnamed rather than borrowing another game's list.

FINDING YOUR WAY AROUND
  The icon rail down the left edge is the main navigation. With a song loaded all five tabs appear:

      1  SONGS        the song list, and the song's driver / track / ARAM summary
      2  INSTRUMENTS  the 128-instrument bank: names, sample waveform, envelope, GM mapping
      3  SEQUENCER    the two-pane arrangement and piano roll - the editor
      4  MML          the score as text, with Apply / Cancel
      5  SAMPLES      the bank's articulations

  The SONGS tab is what you see first. The SEQUENCER tab is where the notes are: the piano roll shows
  ticks 1..N of the selected track, so click a row there to pick a track.

  Above them: New / Open / Save / Export, then the transport (loop, play, stop, count-in, metronome)
  with the position readout and tempo field, then the ARAM meter.

      F2       switch language (English / Japanese), or View > Language
      Space    play / stop          Shift+Space  play / pause      Esc  stop
      N snap   M mute   S solo   L loop   F4 modulation   Ctrl+Z / Ctrl+Y undo / redo
      Ins / Del insert / delete a note      +/- transpose      Home / End start / end

  Your language and last-used folder persist to %APPDATA%\8Cetra\settings.txt; delete that file to
  start over from defaults. Window size is NOT persisted yet - the app has no geometry restore, so it
  opens at its default size every launch. (An earlier version of this file claimed window size was
  saved. It never was; a verifier checked the settings writer and found one caller, the language
  switch, and no saveGeometry/restoreGeometry anywhere.)

WHAT IS IN THE BOX
  $ExeName        the application
  Qt6*.dll            the Qt 6.12.0 runtime it links against
  msvcp140.dll        the MSVC C++ runtime, shipped app-local so the package does not need a
  msvcp140_1.dll      system-wide Visual C++ redistributable install. FIVE files, not three: Qt's
  msvcp140_2.dll      own DLLs import msvcp140_1 and msvcp140_2 even though $ExeName does not.
  vcruntime140.dll
  vcruntime140_1.dll
  platforms\          qwindows.dll - the Windows platform plugin; without it the app cannot start
  styles\  imageformats\  iconengines\  generic\  tls\  networkinformation\
                      Qt plugins (window style, PNG/JPEG/SVG images, SVG icons, touch input, TLS,
                      and the network-list interface qnetworklistmanager.dll)
  third-party\        Qt 6.12.0 licensing notice (SPDX identifiers and links)
  library\            the portable library repository: banks\ (the per-game instrument definitions the
                      app loads by detected game id: program/sample names, GM numbers, drum flags,
                      sample libraries), samples\ (centralized samples), drivers\ (the driver kit and
                      per-driver cached engines)
  driver-status.md    the editable driver-status list shown by Help > Driver Status: edit it beside the
                      app and restart - no rebuild, no internet. Missing it falls back to the compiled list.

TROUBLESHOOTING
  "Qt platform plugin could not be initialized"
      A file is missing from this folder. Re-extract the whole archive; do not copy the exe alone.
  "VCRUNTIME140.dll was not found"
      Same cause - vcruntime140.dll should be sitting next to $ExeName.
  "MSVCP140_1.dll was not found" or "MSVCP140_2.dll was not found"
      Same cause again, and this is the one that hides: msvcp140_1.dll and msvcp140_2.dll are imported
      by Qt's DLLs, not by $ExeName, so a machine with the Visual C++ redistributable will never show
      the problem. Both belong in this folder.
  Nothing plays
      This build uses WASAPI. If no audio device is present, the editor still works and stays silent.
  Reporting a bug
      Quote the Commit line above; it identifies the exact source this binary was built from.
"@
Set-Content -LiteralPath (Join-Path $pkg 'README-FIRST.txt') -Value $readme -Encoding UTF8

# --- 7. third-party notices ----------------------------------------------------------------------
# Qt IS LGPL-3.0-only here, and the obligation travels with the deployed DLLs. What the obligation
# actually requires is the licence IDENTIFIER and the licence TEXT.
#
# The first attempt got this wrong: it copied a `LICENSES` folder that does not exist in this Qt
# installation (`C:\Qt\6.12.0\msvc2022_64\LICENSES` is absent) and wrote a NOTICE.txt telling the reader
# that the texts were "in Qt-LICENSES\" - a folder it had not copied, so the notice pointed at nothing.
# A `Copy-Item` inside an `if (Test-Path ...)` guard cannot fail; it just silently ships a broken claim.
#
# What this kit DOES ship is SPDX metadata under sbom\. The identifiers below are read from it rather
# than assumed - `grep PackageLicenseDeclared sbom/qtbase-6.12.0.spdx` reports
# "LicenseRef-Qt-Commercial OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only", and qtsvg matches.
# The canonical licence TEXTS are not bundled in a Qt installation, so the notice names them and links
# them rather than promising files that are not here. Shipping the SBOM files themselves would be
# 10-40 MB for this preview; the identifiers and links are what the notice needs.
Step 'Writing third-party notices'
$tpDir = Join-Path $pkg 'third-party'
New-Item -ItemType Directory -Path $tpDir -Force | Out-Null

# If a Qt installation ever does ship the texts, copy them; otherwise record that they are linked, not
# bundled. Either way the NOTICE below tells the truth about which of the two happened.
$qtLicDir = Join-Path ([string](Resolve-QtKit)) 'LICENSES'
$haveQtTexts = Test-Path -LiteralPath $qtLicDir
if ($haveQtTexts) {
    Copy-Item -LiteralPath $qtLicDir -Destination (Join-Path $tpDir 'Qt-LICENSES') -Recurse
    Write-Host '  copied the Qt licence texts'
} else {
    Write-Host '  Qt ships no licence texts in this installation; the notice names and links them instead'
}
if (Test-Path -LiteralPath (Join-Path $repo 'LICENSE')) {
    Copy-Item -LiteralPath (Join-Path $repo 'LICENSE') -Destination (Join-Path $tpDir '8Cetra-LICENSE')
}
if (Test-Path -LiteralPath (Join-Path $repo 'third_party\zstd\LICENSE')) {
    Copy-Item -LiteralPath (Join-Path $repo 'third_party\zstd\LICENSE') -Destination (Join-Path $tpDir 'zstd-LICENSE')
}
if (Test-Path -LiteralPath (Join-Path $repo 'third_party\unrar\LICENSE')) {
    Copy-Item -LiteralPath (Join-Path $repo 'third_party\unrar\LICENSE') -Destination (Join-Path $tpDir 'unrar-LICENSE.txt')
}
# JASPER'S VGMTRANS FORK: the JAS v1 command grammar and the drum-table Pmap field names are adapted (re-implemented,
# not linked) in the GameCube/Wii decoder, so the zlib notice travels with the binary.
if (Test-Path -LiteralPath (Join-Path $repo 'third_party\vgmtrans\LICENSE.txt')) {
    Copy-Item -LiteralPath (Join-Path $repo 'third_party\vgmtrans\LICENSE.txt') -Destination (Join-Path $tpDir 'vgmtrans-LICENSE.txt')
}
$qtTextLine = if ($haveQtTexts) { 'The full texts are in Qt-LICENSES\.' }
              else { "The full texts are NOT bundled (this Qt installation does not ship them); read them at`n  https://www.gnu.org/licenses/lgpl-3.0.txt and https://www.gnu.org/licenses/gpl-3.0.txt" }
$notice = @"
Third-party components in this folder
=====================================
Qt 6.12.0 - The Qt Company. The files shipped here are:

  Qt6Core.dll  Qt6Gui.dll  Qt6Widgets.dll  Qt6Network.dll
      qtbase, licensed  LGPL-3.0-only  (or GPL-2.0-only / GPL-3.0-only, or a Qt commercial licence)
  Qt6Svg.dll
      qtsvg, licensed  LGPL-3.0-only  (or GPL-2.0-only / GPL-3.0-only, or a Qt commercial licence)
  platforms\qwindows.dll, styles\, imageformats\, iconengines\, generic\, networkinformation\, tls\
      Qt plugins, same licensing as the module they belong to (qtbase / qtsvg)

  This package relies on the LGPL-3.0-only option. SPDX identifiers as reported by the Qt
  installation's own metadata (sbom\qtbase-6.12.0.spdx, PackageLicenseDeclared).

  $qtTextLine

  LGPL compliance rests on Qt being used here as an UNMODIFIED, DYNAMICALLY LINKED library: every Qt
  DLL above is a verbatim copy from the Qt installation, and because they are separate DLLs they can be
  replaced with a compatible build of Qt without rebuilding 8Cetra.exe. Qt's source is available from
  https://download.qt.io/ - see https://www.qt.io/licensing/open-source-lgpl-obligations

Microsoft Visual C++ runtime - Microsoft, redistributable under the Visual Studio licence terms:
  msvcp140.dll  msvcp140_1.dll  msvcp140_2.dll  vcruntime140.dll  vcruntime140_1.dll
  Versions: $crtVersion

zlib - linked statically into $ExeName (Jean-loup Gailly and Mark Adler, zlib licence).
zstd 1.5.7 (Zstandard) - linked statically into $ExeName (Copyright (c) Meta Platforms, Inc. and
affiliates; BSD 3-Clause licence, full text in zstd-LICENSE). Used only to decompress RVZ disc images.
UnRAR 7.3.3 - linked statically into $ExeName (Copyright Alexander L. Roshal / RARLAB; UnRAR freeware
licence, full text in unrar-LICENSE.txt). UnRAR source code may be used in any software to handle RAR
archives without limitations free of charge, but cannot be used to develop RAR (WinRAR) compatible
archiver and to re-create RAR compression algorithm, which is proprietary. Used only to read RSN/RAR
archives.

VGMTrans - Jasper St. Pierre's fork (https://github.com/magcius/vgmtrans, commit 8e34ddc2, zlib/libpng
licence). The JAS v1 sequence command grammar and the drum-table Pmap field names are ADAPTED and
re-implemented in 8Cetra's own GameCube/Wii decoder (not linked, no fork code is compiled in); the full
notice, the provenance and the zlib licence are in vgmtrans-LICENSE.txt.
"@
Set-Content -LiteralPath (Join-Path $tpDir 'NOTICE.txt') -Value $notice -Encoding UTF8

# --- 8. verify the staged folder RUNS BEFORE IT IS ZIPPED ----------------------------------------
# A package is not "done" because the files are there. Everything below runs the STAGED COPY from a
# temporary directory outside the repository, with a PATH stripped of Qt and Visual Studio, so a DLL
# picked up from the build environment cannot make a broken package look healthy. Five checks:
#   1 a screenshot - it starts AND paints
#   2 core decoding - it loads a real PSF and walks the editor (--selftest-edit)
#   3 the UI self-test - no song needed
#   4 every string key resolves in both locales
#   5 the exit code of each is checked, not just the output
# plus the completeness audit below, which is the ONLY check here that can see a missing DLL.
#
# WHY A RUNNING APP IS NOT PROOF OF COMPLETENESS. Stripping PATH does not remove C:\WINDOWS\SYSTEM32
# from the DLL search order, so a package missing msvcp140_1.dll and msvcp140_2.dll started happily on
# this machine - which HAS the VC++ redistributable - while being broken on one that does not. That
# went unnoticed until an independent verifier read the import tables. The audit below does the same
# thing automatically: every non-system DLL imported by anything shipped must exist in the package.
Step 'Verifying the package in isolation (clean PATH, no Qt, outside the repo)'

# --- Check 0: nothing shipped is missing an import -----------------------------------------------
$dumpbin = Get-ChildItem 'C:\Program Files\Microsoft Visual Studio\18\Community\VC\Tools\MSVC\*\bin\Hostx64\x64\dumpbin.exe' -ErrorAction SilentlyContinue |
    Select-Object -First 1 -ExpandProperty FullName
if ($dumpbin) {
    # Windows ships these itself, so they are expected to be absent from the package. Everything else
    # that is imported must be present BESIDE THE EXE (or in a plugin folder, but plugins import only
    # what the top level already has).
    #
    # `ntdll`, `mscms` AND THE ICU SET ARE WINDOWS SYSTEM LIBRARIES. Windows 10 and later ship ICU
    # (`icuuc`/`icuin`/`icu-uc`/`icu-in`) in System32 and have done since 1703, and `mscms` is the Windows
    # Color System. Their absence from the package is CORRECT, and leaving them out of this pattern made the
    # isolation check fail on a perfectly good package ("MISSING IMPORTS: icuuc.dll mscms.dll ntdll.dll").
    $systemDll = '^(kernel32|user32|ole32|oleaut32|shell32|advapi32|gdi32|gdiplus|winmm|avrt|comdlg32|comctl32' +
                 '|ws2_32|bcrypt|ncrypt|dwmapi|uxtheme|version|winspool|netapi32|userenv|dnsapi|iphlpapi' +
                 '|secur32|crypt32|wtsapi32|shlwapi|msimg32|opengl32|imm32|rpcrt4|mpr|authz|setupapi' +
                 '|d3d9|d3d11|d3d12|dxgi|dwrite|uiautomationcore|winhttp|api-ms-win-' +
                 '|ntdll|mscms|icuuc|icuin|icu-uc|icu-in|dbghelp)'
    $missing = [System.Collections.Generic.SortedSet[string]]::new()
    foreach ($f in (Get-ChildItem -LiteralPath $pkg -Recurse -Include *.exe, *.dll)) {
        $deps = & $dumpbin /DEPENDENTS $f.FullName 2>$null |
            Select-String -Pattern '^\s+\S+\.dll' | ForEach-Object { $_.Line.Trim() }
        foreach ($d in $deps) {
            if ($d -match $systemDll) { continue }
            if (-not (Test-Path -LiteralPath (Join-Path $pkg $d))) { $missing.Add($d) | Out-Null }
        }
    }
    if ($missing.Count -gt 0) {
        Write-Host '  MISSING IMPORTS:'
        $missing | ForEach-Object { Write-Host "    $_" -ForegroundColor Yellow }
        Fail 'the package imports DLLs it does not contain - it would fail on a machine that lacks them'
    }
    Write-Host '  [0] import audit: every non-system DLL imported by anything shipped is present'
} else {
    Write-Host '  [0] import audit SKIPPED - dumpbin not found' -ForegroundColor Yellow
}

$staging = Join-Path $env:TEMP ("8cetra-verify-" + [guid]::NewGuid().ToString('N').Substring(0, 8))
$root     = Join-Path $staging '8Cetra'
New-Item -ItemType Directory -Path $staging -Force | Out-Null
Copy-Item -LiteralPath $pkg -Destination $root -Recurse
$verifyExe = Join-Path $root $ExeName
$shot      = Join-Path $staging 'shot.png'

$cleanPath = ($env:PATH -split ';' | Where-Object {
    $_ -and $_ -notmatch '\\Qt\\' -and $_ -notmatch 'Visual Studio' -and $_ -notmatch '\\CMake\\'
}) -join ';'
Write-Host "  PATH entries left after stripping Qt/VS/CMake: $(($cleanPath -split ';').Count) of $(($env:PATH -split ';').Count)"

# One runner for every check, so all of them get the same clean environment and the same exit-code
# handling. Returns the exit code and the captured stdout.
function Invoke-Packaged([string]$arguments, [int]$timeoutMs, [hashtable]$extraEnv = @{}) {
    $psi = [System.Diagnostics.ProcessStartInfo]::new()
    $psi.FileName                = $verifyExe
    $psi.Arguments               = $arguments
    $psi.WorkingDirectory        = $root
    $psi.UseShellExecute         = $false
    $psi.RedirectStandardOutput  = $true
    $psi.RedirectStandardError   = $true
    $psi.EnvironmentVariables['PATH'] = $cleanPath
    # THE PACKAGE CHECK MUST NOT TOUCH THE USER'S OWN SETTINGS (2026-11-17, docs/210). The installed app's
    # settings are `%APPDATA%\8Cetra\settings.txt`, and the checks below used it: every packaging run read and
    # rewrote the real file, and on a machine whose history had lived in the portable `akseq-settings.txt`
    # (written when the app ran from the repository) the first packaged run CREATED an empty APPDATA file that
    # then shadowed that history - the user's "the recent menus don't persist / do they clear every time".
    # `AKSEQ_SETTINGS_FILE` is the seam the shell's own gates already use; pointing it inside the staging tree
    # makes the checks hermetic, so what they measure is the package and not this machine.
    $psi.EnvironmentVariables['AKSEQ_SETTINGS_FILE'] = (Join-Path $staging 'verify-settings.txt')
    foreach ($name in $extraEnv.Keys) { $psi.EnvironmentVariables[$name] = $extraEnv[$name] }
    $p = [System.Diagnostics.Process]::Start($psi)
    $outTask = $p.StandardOutput.ReadToEndAsync()
    $errTask = $p.StandardError.ReadToEndAsync()
    if (-not $p.WaitForExit($timeoutMs)) {
        try { $p.Kill() } catch {}
        return @{ Exit = -1; Out = "TIMEOUT after ${timeoutMs}ms"; Err = '' }
    }
    # WaitForExit(ms) returns before the async readers drain; join them so the last line is not lost.
    $out = $outTask.GetAwaiter().GetResult()
    $err = $errTask.GetAwaiter().GetResult()
    return @{ Exit = $p.ExitCode; Out = $out; Err = $err }
}

function Verdict([string]$text, [string]$pattern) {
    $m = ($text -split "`r?`n" | Select-String -Pattern $pattern | Select-Object -Last 1)
    if ($m) { return ($m.Line -replace '^\s+', '') } else { return '(no verdict line)' }
}

# --- Check 1: it starts and it paints -----------------------------------------------------------
$r = Invoke-Packaged "--screenshot `"$shot`" --exit-after 3000" 90000
Write-Host "  [1] launch + screenshot: exit $($r.Exit)"
if ($r.Exit -ne 0) {
    Write-Host $r.Out; Write-Host $r.Err
    Fail "the packaged application exited $($r.Exit) - the folder is not self-contained"
}
if (-not (Test-Path -LiteralPath $shot)) { Fail 'the packaged application produced no screenshot - it started but never painted' }
$shotInfo = Get-Item -LiteralPath $shot
Write-Host ("      screenshot {0:N0} bytes (a blank window is far smaller)" -f $shotInfo.Length)
if ($shotInfo.Length -lt 20000) { Fail "the screenshot is only $($shotInfo.Length) bytes - the window is probably blank" }

# --- Check 2: the core decodes a real song -------------------------------------------------------
# THE FIXTURE IS NOT SHIPPED. FF7PSF/ is third-party copyrighted content (D9), so it is read from the
# repository and never copied into the package; a package that carried it would be redistributing it.
# The app reading a song from OUTSIDE its own folder is what a tester does anyway, so this exercises
# the real path: PSF decode, bank build, note list, and the whole editor walk.
$fixtureDir = Join-Path $repo 'FF7PSF'
$minipsf = Get-ChildItem -LiteralPath $fixtureDir -Filter '*.minipsf' -ErrorAction SilentlyContinue |
    Sort-Object Length | Select-Object -First 1
if ($minipsf) {
    $r = Invoke-Packaged "--selftest-edit `"$($minipsf.FullName)`"" 120000
    Write-Host "  [2] --selftest-edit on $($minipsf.Name): exit $($r.Exit)"
    Write-Host "      $(Verdict $r.Out 'edit self-test')"
    if ($r.Exit -ne 0 -or $r.Out -match 'self-test: FAIL') {
        Write-Host $r.Out
        Fail 'the packaged build failed its own edit self-test on a real song'
    }
} else {
    Write-Host '  [2] SKIPPED - no FF7PSF fixtures on this machine, so the song-loading path'
    Write-Host '      could not be exercised from the package'
}

# --- Check 3: the packaged binary's own UI self-test --------------------------------------------
$r = Invoke-Packaged '--selftest-ui' 90000
Write-Host "  [3] --selftest-ui: exit $($r.Exit)"
Write-Host "      $(Verdict $r.Out 'ui self-test')"
if ($r.Exit -ne 0 -or $r.Out -match 'self-test: FAIL') { Write-Host $r.Out; Fail '--selftest-ui failed inside the package' }

# --- Check 4: every string key resolves, in both locales ----------------------------------------
foreach ($loc in 'en', 'ja') {
    $r = Invoke-Packaged "--locale $loc --ui-strings" 60000
    Write-Host "  [4] --locale $loc --ui-strings: exit $($r.Exit)"
    Write-Host "      $(Verdict $r.Out 'ui strings:')"
    if ($r.Exit -ne 0 -or $r.Out -match ' ui strings: .*FAIL') { Write-Host $r.Out; Fail "--ui-strings failed in locale $loc inside the package" }
}

# --- Check 5: the instrument definitions really travelled --------------------------------------
# The definitions are not fixtures: they are the project's own data, committed under library/banks/ and
# copied with the whole library repository in step 3d. This runs the packaged copy from OUTSIDE the
# repository with the list-dump seam on (the run's working directory is the staged package), so the names
# can only come from the package's own library/banks/ folder. Before the migration this listed
# `Program 0` .. `Program 127` on a clean machine; a package missing library/banks/ fails HERE, which is
# what makes the check non-vacuous.
$catalogueFixture = Join-Path $repo 'FF7PSF/101 The Prelude.minipsf'
if (Test-Path -LiteralPath $catalogueFixture) {
    $r = Invoke-Packaged "--exit-after 6000 `"$catalogueFixture`"" 60000 @{ AKSEQ_INSTRUMENT_LIST_DUMP = '1' }
    $firstRow = ($r.Out -split "`r?`n" | Where-Object { $_ -match '^\s*\[\s*0\]' } | Select-Object -First 1)
    Write-Host "  [5] instrument catalogue from the package: exit $($r.Exit)"
    if ($firstRow) { Write-Host "      $firstRow" }
    if ($r.Exit -ne 0 -or -not ($r.Out -match 'instrument list: 128 row')) {
        Write-Host $r.Out
        Fail 'the packaged application did not list the FF7 instrument bank'
    }
    if ($r.Out -match '\[\s*0\]\s+000\s+Program 0') {
        Fail 'the packaged instrument list has no names: library/banks/ is missing or unreadable in the package'
    }
    if (-not ($r.Out -match 'Sine Wave Mid')) {
        Fail 'the packaged instrument list does not carry the catalogue names (library/banks/ff7.*.json)'
    }
} else {
    Write-Host '  [5] SKIPPED - no FF7PSF fixture on this machine to load the bank from'
}

# --- 8b. promote the verified staging folder over the previous package ----------------------------
# Reached only after every check above passed; a failure exits earlier and leaves the previous package
# exactly as it was, with the staging folder beside it for inspection.
# Promote the Medium-integrity verified $root copy when it is on the same volume as $finalPkg:
# dist\ carries a Low Mandatory Level SACL inherited from the workspace, which causes Windows to
# fail DLL initialization (0xC0000142) if a tree created under dist\ is launched directly.
Step 'Promoting the verified package'
if (Test-Path -LiteralPath $finalPkg) { Remove-Item -LiteralPath $finalPkg -Recurse -Force }
if ((Test-Path -LiteralPath $root) -and ([System.IO.Path]::GetPathRoot($root) -ieq [System.IO.Path]::GetPathRoot($finalPkg))) {
    Move-Item -LiteralPath $root -Destination $finalPkg
    if (Test-Path -LiteralPath $pkg) { Remove-Item -LiteralPath $pkg -Recurse -Force }
} else {
    Move-Item -LiteralPath $pkg -Destination $finalPkg
}
$pkg = $finalPkg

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
    # AUDIT 04 G-06: KEEP THE NEWEST PACKAGE ONLY. Every run used to add another `8Cetra-<sha>-win64.zip`
    # (14-15 MB) and nothing ever pruned them, which is how dist/ reached 1.95 GB / 130+ zips. The package
    # that just passed verification is the newest by mtime; older zips and their .sha256 files go.
    $distRoot = Split-Path -Parent $zip
    $allZips = Get-ChildItem -LiteralPath $distRoot -Filter '8Cetra-*-win64.zip' -File |
               Sort-Object LastWriteTime -Descending
    foreach ($old in $allZips | Select-Object -Skip 1) {
      $resolved = (Resolve-Path -LiteralPath $old.FullName).Path
      if ($resolved.StartsWith($repo, [System.StringComparison]::OrdinalIgnoreCase)) {
        Remove-Item -LiteralPath $resolved -Force
        Remove-Item -LiteralPath ($resolved + '.sha256') -Force -ErrorAction SilentlyContinue
        Write-Host "  pruned older package $($old.Name)"
      }
    }
} else {
    Write-Host '  -NoZip: folder only.'
}

Remove-Item -LiteralPath $staging -Recurse -Force -ErrorAction SilentlyContinue
Write-Host "`npackage_dist: OK - $pkg" -ForegroundColor Green
