# publish_release.ps1 - turn the current tree into a tagged, downloadable 8Cetra release.
#
# WHAT THIS IS FOR. The application's self-updater reads a GitHub release: its tag is the version, its body is
# the "what's new" text, and its assets are the package, the package's SHA-256 and the file manifest. This script
# produces all of those from one command, so a release is not a hand-run sequence with a step that can be
# forgotten (docs/146).
#
# WHAT IT WRITES INTO THE PACKAGE, AND WHY THE APP NEEDS IT:
#   release.json   the gate that says "this is a packaged public release, check this feed". A build tree has no
#                  such file, so development builds never phone home and never prompt.
#   files.json     every shipped file with its SHA-256. The updater verifies the staged package against it before
#                  swapping, and uses it to tell the user's own files (theme.qss, portable settings) from shipped
#                  ones, so an update keeps them.
#
# THE TOKEN IS YOURS, NOT THE APP'S. Publishing needs a GitHub token with repository write access; it is read
# from $env:GITHUB_TOKEN and is never written to a file that ships or to the repository. The updater itself only
# ever reads the PUBLIC release feed - a token inside the application would be extractable, which is why the
# repository must be public for in-app updates to work at all.
#
# Usage:
#   pwsh -File tools/publish_release.ps1 -DryRun                 package, manifest, zip, print the plan; no network
#   pwsh -File tools/publish_release.ps1 -NotesFile docs/releases/0.8.0.md
#   pwsh -File tools/publish_release.ps1 -Channel beta -Prerelease
#
# The release notes default to the commits since the previous tag; -NotesFile overrides them.

[CmdletBinding()]
param(
    # Version tag name, without the leading "v". Default: read from core/include/akseq/version.h (the one place
    # the version lives -- the root CMakeLists reads the same header).
    [string]$Version = '',
    # "stable" or "beta". A beta release is marked prerelease on GitHub, and stable installs do not offer it.
    [ValidateSet('stable', 'beta')]
    [string]$Channel = 'stable',
    # Mark the GitHub release as a prerelease even on the stable channel (useful for a release candidate).
    [switch]$Prerelease,
    # Release notes (markdown). Default: commit subjects since the previous tag.
    [string]$NotesFile = '',
    # Optional macOS archive (`8Cetra-<version>-macos-x86_64.zip`) to publish beside the Windows package. The
    # in-app updater does not consume it; it is the manual-download artifact produced on the Mac (AGENTS.md
    # section 14). Its sibling `.sha256` is uploaded too, and generated when the Mac did not write one.
    [string]$MacPackage = '',
    # Owner/repo that receives the release.
    [string]$Repo = 'matvtssf/8Cetra',
    # Feed URL written into release.json. Defaults to this repository's latest release.
    [string]$Feed = '',
    # Do everything except the network calls: package, manifest, zip, hashes, plan.
    [switch]$DryRun,
    # Package from an existing dist\8Cetra folder instead of running package_dist.ps1.
    [switch]$UseExistingPackage,
    # Do not create/push the git tag.
    [switch]$NoTag,
    # Allow publishing from a working tree that has uncommitted changes (not recommended: the package is built
    # from those changes, and the tag will not reproduce them).
    [switch]$AllowDirty,
    # Build tree for package_dist.ps1.
    [string]$BuildDir = 'build-ui'
)

$ErrorActionPreference = 'Stop'

$repoRoot = $PSScriptRoot | Split-Path -Parent
$distDir = Join-Path $repoRoot 'dist'
$packageDir = Join-Path $distDir '8Cetra'
$versionHeader = Join-Path $repoRoot 'core/include/akseq/version.h'

function Step([string]$message) { Write-Host "`n=== $message" -ForegroundColor Cyan }
function Fail([string]$message) { Write-Host "publish_release: $message" -ForegroundColor Red; exit 1 }
function Note([string]$message) { Write-Host "  $message" }

# --- 1. resolve the version -------------------------------------------------------------------------------
Step 'Resolving the version'

$headerText = Get-Content -LiteralPath $versionHeader -Raw
if (-not ($headerText -match 'kMajor\s*=\s*(\d+)')) { Fail 'core/include/akseq/version.h has no kMajor' }
$major = [int]$Matches[1]
if (-not ($headerText -match 'kMinor\s*=\s*(\d+)')) { Fail 'core/include/akseq/version.h has no kMinor' }
$minor = [int]$Matches[1]
if (-not ($headerText -match 'kPatch\s*=\s*(\d+)')) { Fail 'core/include/akseq/version.h has no kPatch' }
$patch = [int]$Matches[1]
$headerVersion = "$major.$minor.$patch"

if ([string]::IsNullOrWhiteSpace($Version)) {
    $Version = $headerVersion
} elseif ($Version -ne $headerVersion) {
    Fail "the requested version '$Version' does not match core/include/akseq/version.h ('$headerVersion'). " +
         'Bump the header first: the tag, the binary and the update feed must agree.'
}
if ($Version -notmatch '^\d+\.\d+\.\d+$') { Fail "the version '$Version' is not major.minor.patch" }
$tag = "v$Version"
$isPrerelease = ($Channel -eq 'beta') -or $Prerelease.IsPresent

if ([string]::IsNullOrWhiteSpace($Feed)) { $Feed = "https://api.github.com/repos/$Repo/releases/latest" }
Note "version: $Version"
Note "tag:     $tag"
Note "channel: $Channel"
Note "feed:    $Feed"

# --- 2. the tree must be the tree the tag will record -----------------------------------------------------
Step 'Checking the working tree'
Push-Location $repoRoot
try {
    $dirty = @(git status --porcelain --untracked-files=no)
    if ($dirty.Count -gt 0) {
        $lines = ($dirty | Select-Object -First 12) -join "`n  "
        if (-not $AllowDirty) {
            Fail "the working tree has uncommitted changes:`n  $lines`n" +
                 'Commit them, or pass -AllowDirty to publish a build that the tag will not reproduce.'
        }
        Note "WARNING: publishing with $($dirty.Count) uncommitted file(s); the tag will not reproduce this package"
    } else {
        Note 'clean: the tag will reproduce this package'
    }
    $existingTag = @(git tag --list $tag)
    if ($existingTag.Count -gt 0) {
        Fail "tag $tag already exists. Releases are immutable: bump kPatch (or kMinor) in the version header."
    }
} finally {
    Pop-Location
}

# --- 3. build and package ---------------------------------------------------------------------------------
Step 'Producing the package'
if (-not $UseExistingPackage) {
    $packScript = Join-Path $repoRoot 'tools/package_dist.ps1'
    if (-not (Test-Path -LiteralPath $packScript)) { Fail "missing $packScript" }
    Note "running package_dist.ps1 -BuildDir $BuildDir (rebuilds from the current sources)"
    & $packScript -BuildDir $BuildDir
    if ($LASTEXITCODE -ne 0) { Fail 'package_dist.ps1 failed; nothing was published' }
} else {
    Note 'using the existing dist\8Cetra folder (-UseExistingPackage)'
}
$exePath = Join-Path $packageDir '8Cetra.exe'
if (-not (Test-Path -LiteralPath $exePath)) { Fail "no packaged executable at $exePath; run tools/package_dist.ps1" }

# THE PACKAGE MUST BE THE VERSION BEING TAGGED. Asking the binary itself is the only check that cannot be fooled
# by a stale folder: it runs the same code the About dialog and the update check read.
$probe = & $exePath --version 2>&1 | Select-Object -First 1
$probeText = if ($probe -is [System.Array]) { $probe[0].ToString() } else { "$probe" }
if ($probeText -notmatch '(\d+)\.(\d+)\.(\d+)') { Fail "the packaged executable did not report a version (output: '$probeText')" }
$exeVersion = "$($Matches[1]).$($Matches[2]).$($Matches[3])"
if ($exeVersion -ne $Version) {
    Fail "the packaged executable reports $exeVersion but this release is $Version; repackage from the tagged sources"
}
Note "packaged executable reports: $probeText"

# --- 3a. the package's library/ must contain project data only --------------------------------------------
# A development tree keeps local game fixtures (ROMs, PSF data, N64S set images) gitignored underneath
# library/. The packagers exclude them, but this is checked AGAIN here because -UseExistingPackage
# bypasses package_dist's copy step; the publisher is the last place a stray ROM can be stopped.
Step 'Checking the package for game fixtures'
$allowedLibraryExtensions = @('.json', '.md', '.wav', '.fermatax')
$libraryPkg = Join-Path $packageDir 'library'
if (-not (Test-Path -LiteralPath $libraryPkg)) { Fail 'the package has no library/ folder; refusing to publish it' }
$strayLibrary = @(Get-ChildItem -LiteralPath $libraryPkg -Recurse -File -ErrorAction SilentlyContinue |
                  Where-Object { $allowedLibraryExtensions -notcontains $_.Extension.ToLowerInvariant() })
if ($strayLibrary.Count -gt 0) {
    $names = ($strayLibrary | Select-Object -First 8 | ForEach-Object {
        $_.FullName.Substring($packageDir.Length).TrimStart('\', '/') -replace '\\', '/'
    }) -join ', '
    Fail "the package's library/ contains game fixtures or other non-project data ($names); refusing to publish it"
}
Note "library/: no game fixtures ($($allowedLibraryExtensions -join ', ') only)"

# --- 4. the files the updater needs inside the package ----------------------------------------------------
Step 'Writing release.json and files.json into the package'

$gate = [ordered]@{
    version = $Version
    channel = $Channel
    feed    = $Feed
}
$gatePath = Join-Path $packageDir 'release.json'
($gate | ConvertTo-Json -Depth 4) | Set-Content -LiteralPath $gatePath -Encoding UTF8
Note "release.json: $gatePath"

$files = @()
$manifestSkip = @('files.json')
$packageFiles = Get-ChildItem -LiteralPath $packageDir -Recurse -File | Sort-Object FullName
foreach ($file in $packageFiles) {
    $relative = $file.FullName.Substring($packageDir.Length).TrimStart('\', '/') -replace '\\', '/'
    if ($manifestSkip -contains $relative) { continue }
    $hash = (Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
    $files += [ordered]@{ path = $relative; sha256 = $hash; size = $file.Length }
}
$manifest = [ordered]@{
    version = $Version
    channel = $Channel
    files   = $files
}
$manifestPath = Join-Path $packageDir 'files.json'
($manifest | ConvertTo-Json -Depth 5) | Set-Content -LiteralPath $manifestPath -Encoding UTF8
Note "files.json: $($files.Count) shipped file(s), $([math]::Round($manifestPath.Length / 1KB, 1)) KB of manifest"

# --- 5. the versioned archive the updater downloads -------------------------------------------------------
Step 'Creating the release archive'

$zipName = "8Cetra-$Version-win64.zip"
$zipPath = Join-Path $distDir $zipName
if (Test-Path -LiteralPath $zipPath) { Remove-Item -LiteralPath $zipPath -Force }
Compress-Archive -LiteralPath $packageDir -DestinationPath $zipPath -CompressionLevel Optimal
$zipSize = (Get-Item -LiteralPath $zipPath).Length
$zipHash = (Get-FileHash -LiteralPath $zipPath -Algorithm SHA256).Hash.ToLowerInvariant()
$checksumPath = "$zipPath.sha256"
Set-Content -LiteralPath $checksumPath -Value "$zipHash  $zipName" -Encoding ASCII
Note "archive:  $zipName ($([math]::Round($zipSize / 1MB, 1)) MB)"
Note "sha256:   $zipHash"

# --- 5b. the macOS archive, when one was supplied ---------------------------------------------------------
# The Windows updater has no macOS payload to validate, so this archive is deliberately only an asset: the
# mac app is a manual download until its updater path exists. The name is checked against the version because
# a mac zip built for the wrong release is otherwise indistinguishable from the right one in the asset list.
$macZipPath = $null
$macChecksumPath = $null
$macZipName = $null
if (-not [string]::IsNullOrWhiteSpace($MacPackage)) {
    Step 'Checking the macOS archive'
    $macZipPath = if ([System.IO.Path]::IsPathRooted($MacPackage)) { $MacPackage } else { Join-Path $repoRoot $MacPackage }
    if (-not (Test-Path -LiteralPath $macZipPath)) { Fail "no macOS archive at $macZipPath" }
    $macZipName = Split-Path -Leaf $macZipPath
    if ($macZipName -notmatch [regex]::Escape($Version)) {
        Fail "the macOS archive '$macZipName' does not name release $Version"
    }
    # THE SAME FIXTURE GATE FOR THE MAC ARCHIVE. The Mac packager extracts library/ from git, but a
    # hand-assembled or stale archive must not publish game ROMs or the old duplicate banks/ copy.
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $macZip = [System.IO.Compression.ZipFile]::OpenRead($macZipPath)
    try {
        $macStray = @($macZip.Entries | Where-Object {
            -not $_.FullName.EndsWith('/') -and $_.FullName -match '/library/' -and
            $allowedLibraryExtensions -notcontains [System.IO.Path]::GetExtension($_.FullName).ToLowerInvariant()
        })
        $macLegacyBanks = @($macZip.Entries | Where-Object { $_.FullName -match '^8Cetra\.app/Contents/MacOS/banks(/|$)' })
        $macCatalog = @($macZip.Entries | Where-Object { $_.FullName -eq '8Cetra.app/Contents/MacOS/library/banks/ff7.instruments.json' })
    } finally {
        $macZip.Dispose()
    }
    if ($macStray.Count -gt 0) {
        $names = ($macStray | Select-Object -First 8 | ForEach-Object { $_.FullName }) -join ', '
        Fail "the macOS archive's library/ contains game fixtures or other non-project data ($names); refusing to publish it"
    }
    if ($macLegacyBanks.Count -gt 0) { Fail 'the macOS archive contains a legacy Contents/MacOS/banks/ copy; refusing to publish it' }
    if ($macCatalog.Count -eq 0) { Fail 'the macOS archive has no library/banks/ff7.instruments.json; refusing to publish it' }
    Note 'macOS library/: no game fixtures, no legacy banks/ copy'
    $macChecksumPath = "$macZipPath.sha256"
    if (-not (Test-Path -LiteralPath $macChecksumPath)) {
        $macHash = (Get-FileHash -LiteralPath $macZipPath -Algorithm SHA256).Hash.ToLowerInvariant()
        Set-Content -LiteralPath $macChecksumPath -Value "$macHash  $macZipName" -Encoding ASCII
    }
    $macHash = (Get-FileHash -LiteralPath $macZipPath -Algorithm SHA256).Hash.ToLowerInvariant()
    Note "macOS archive: $macZipName ($([math]::Round((Get-Item -LiteralPath $macZipPath).Length / 1MB, 1)) MB)"
    Note "sha256:        $macHash"
}

# --- 6. notes ---------------------------------------------------------------------------------------------
Step 'Preparing release notes'
if (-not [string]::IsNullOrWhiteSpace($NotesFile)) {
    $notesPath = if ([System.IO.Path]::IsPathRooted($NotesFile)) { $NotesFile } else { Join-Path $repoRoot $NotesFile }
    if (-not (Test-Path -LiteralPath $notesPath)) { Fail "no notes file at $notesPath" }
    $notes = Get-Content -LiteralPath $notesPath -Raw
    Note "notes from $NotesFile"
} else {
    Push-Location $repoRoot
    try {
        $previousTag = @(git tag --list 'v*' --sort=-creatordate | Select-Object -First 1)
        $range = if ($previousTag.Count -gt 0) { "$previousTag..HEAD" } else { 'HEAD' }
        $commits = @(git log --pretty=format:'- %s' $range)
        $notes = "## 8Cetra $Version`n`n" + ($commits -join "`n")
        Note "notes generated from $($commits.Count) commit subject(s) since $range"
    } finally {
        Pop-Location
    }
}

# --- 7. dry run stops here ---------------------------------------------------------------------------------
if ($DryRun) {
    Step 'DRY RUN: nothing was tagged, uploaded or released'
    Note "would tag:     $tag"
    Note "would release: $Repo ($(if ($isPrerelease) { 'prerelease' } else { 'release' }))"
    Note "assets:        $zipName"
    Note "               $zipName.sha256"
    Note "               files.json"
    if ($macZipPath) {
        Note "               $macZipName"
        Note "               $macZipName.sha256"
    }
    Note "gate feed:     $Feed"
    if ($Channel -eq 'stable') {
        Note 'reminder: the application can only READ this release once the repository is public'
    }
    exit 0
}

# --- 8. publish -------------------------------------------------------------------------------------------
Step 'Publishing'

$token = $env:GITHUB_TOKEN
if ([string]::IsNullOrWhiteSpace($token)) {
    Fail 'set $env:GITHUB_TOKEN to a token with repository write access (it is never stored by this script)'
}
$headers = @{
    Authorization          = "Bearer $token"
    Accept                 = 'application/vnd.github+json'
    'X-GitHub-Api-Version' = '2022-11-28'
    'User-Agent'           = '8Cetra-release-script'
}

if (-not $NoTag) {
    Push-Location $repoRoot
    try {
        git tag $tag
        if ($LASTEXITCODE -ne 0) { Fail "could not create tag $tag" }
        git push origin $tag
        if ($LASTEXITCODE -ne 0) { Fail "could not push tag $tag" }
        Note "tagged and pushed $tag"
    } finally {
        Pop-Location
    }
}

$releaseBody = [ordered]@{
    tag_name         = $tag
    name             = "8Cetra $Version"
    body             = $notes
    draft            = $false
    prerelease       = $isPrerelease
}
try {
    $release = Invoke-RestMethod -Method Post -Uri "https://api.github.com/repos/$Repo/releases" `
                                  -Headers $headers -Body ($releaseBody | ConvertTo-Json -Depth 4) `
                                  -ContentType 'application/json'
} catch {
    Fail "could not create the release: $($_.Exception.Message)`n" +
         'The tag may already have a release; releases are immutable, so bump the version instead.'
}
Note "release created: $($release.html_url)"

function Publish-Asset([string]$path, [string]$name, [string]$contentType) {
    $encoded = [uri]::EscapeDataString($name)
    $uri = "https://uploads.github.com/repos/$Repo/releases/$($release.id)/assets?name=$encoded"
    $result = Invoke-WebRequest -Method Post -Uri $uri -Headers $headers -InFile $path -ContentType $contentType
    if ($result.StatusCode -ne 201) { Fail "asset upload failed for $name (HTTP $($result.StatusCode))" }
    Note "uploaded $name"
}

Publish-Asset $zipPath $zipName 'application/zip'
Publish-Asset $checksumPath "$zipName.sha256" 'text/plain'
Publish-Asset $manifestPath 'files.json' 'application/json'
if ($macZipPath) {
    Publish-Asset $macZipPath $macZipName 'application/zip'
    Publish-Asset $macChecksumPath "$macZipName.sha256" 'text/plain'
}

# --- 9. the check a client would do ----------------------------------------------------------------------
Step 'Verifying the published feed'

$anonHeaders = @{ Accept = 'application/vnd.github+json'; 'User-Agent' = '8Cetra-release-script' }
try {
    $latest = Invoke-RestMethod -Uri "https://api.github.com/repos/$Repo/releases/latest" -Headers $anonHeaders
    if ($latest.tag_name -eq $tag) {
        Note "anonymous client sees $($latest.tag_name) (the in-app check will work)"
    } else {
        Note "WARNING: the anonymous 'latest' is $($latest.tag_name), not $tag. A prerelease is skipped by the " +
             "'latest' endpoint; publish a stable release for automatic updates to offer it."
    }
} catch {
    Note 'NOT ANONYMOUSLY VISIBLE: the repository is private (or the release is a draft), so a shipped client'
    Note 'cannot read it. In-app updates start working when the repository is made public.'
}

Write-Host "`npublish_release: $tag published" -ForegroundColor Green
Write-Host "  release: $($release.html_url)"
Write-Host "  feed:    $Feed"
Write-Host "`nNext: update the package on your own machine with the same release (the app will offer it to users)."
