# ninja_locked.ps1 - run ninja in the ONE shared build tree under a machine-wide lock.
#
# WHY THIS EXISTS. FF5, FF6, the ARAM work and the Lead all build in `build-ui` at the same time. Ninja has no
# build-directory lock: two ninja processes in one tree will compile the same object into the same path
# concurrently and can link the same executable twice, which produces errors that look like source defects
# (LNK1104, truncated .obj, a binary that is half of two builds) and cost a round to diagnose. The lock is a
# named mutex, so it is released even if a builder is interrupted.
#
# USAGE (same arguments as ninja, the tree is implied):
#
#     pwsh -File tools/ninja_locked.ps1                 # build the default target
#     pwsh -File tools/ninja_locked.ps1 akseq_core      # one target
#     pwsh -File tools/ninja_locked.ps1 -j 4            # pass flags through
#
# It dot-sources tools/devshell.ps1 first, so cl/cmake/ninja/ctest and Qt's bin are on PATH. It does NOT
# launch anything through a .cmd/.bat (the user's rule) and never touches a running process.
param(
    [Parameter(ValueFromRemainingArguments = $true)]
    [string[]]$NinjaArgs,
    [string]$BuildDir = 'build-ui',
    [int]$TimeoutSeconds = 3600
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot

. (Join-Path $PSScriptRoot 'devshell.ps1') *> $null

$mutex = New-Object System.Threading.Mutex($false, 'Global\8CetraNinjaBuild')
$held = $false
try {
    $held = $mutex.WaitOne([TimeSpan]::FromSeconds($TimeoutSeconds))
    if (-not $held) {
        Write-Host "ninja_locked: could not take the build lock within $TimeoutSeconds s" -ForegroundColor Red
        exit 5
    }
    Write-Host "ninja_locked: lock held; building '$BuildDir' $($NinjaArgs -join ' ')"
    $ninjaArgs = @('-C', (Join-Path $root $BuildDir)) + $NinjaArgs
    & ninja @ninjaArgs
    exit $LASTEXITCODE
}
finally {
    if ($held) { $mutex.ReleaseMutex() | Out-Null }
    $mutex.Dispose()
}
