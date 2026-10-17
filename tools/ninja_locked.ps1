# ninja_locked.ps1 - run ninja in the ONE shared build tree under a machine-wide lock.
#
# WHY THIS EXISTS. FF5, FF6, the ARAM work and the Lead all build in `build-ui` at the same time. Ninja has no
# build-directory lock: two ninja processes in one tree will compile the same object into the same path
# concurrently and can link the same executable twice, which produces errors that look like source defects
# (LNK1104, truncated .obj, a binary that is half of two builds) and cost a round to diagnose. The lock is a
# named mutex, so it is released even if a builder is interrupted.
#
# USAGE (everything that is not -BuildDir or -TimeoutSeconds is passed to ninja verbatim):
#
#     pwsh -File tools/ninja_locked.ps1                    # build the default target
#     pwsh -File tools/ninja_locked.ps1 akseq_core         # one target
#     pwsh -File tools/ninja_locked.ps1 -j 4               # flags pass through
#     pwsh -File tools/ninja_locked.ps1 -BuildDir build-ui
#
# WHY THERE IS NO `param()` BLOCK, and this is the whole point of the file's second revision. The first version
# declared `[Parameter(ValueFromRemainingArguments = $true)][string[]]$NinjaArgs` BEFORE `$BuildDir`, and under
# `pwsh -File` that is unusable in two separate ways, both proved by two agents independently before they found
# a workaround:
#
#   * with NO arguments, `pwsh -File` binds an EMPTY STRING into the remaining-arguments array, so ninja was
#     handed an empty target and died with `ninja: error: empty path` on every invocation;
#   * with one argument, `pwsh -File tools/ninja_locked.ps1 akseq_core`, the named `$BuildDir` swallowed it and
#     ninja was told to chdir to `...\akseq_core`.
#
# Reading `$args` and parsing the two switches by hand removes the binding rules from the question entirely,
# and the empty strings are dropped rather than forwarded. A wrapper nobody can call is worse than no wrapper,
# because the workaround is an unlocked `ninja -C build-ui`.
$argv = @($args | Where-Object { $_ -ne '' -and $null -ne $_ })
$buildDir = 'build-ui'
$timeoutSeconds = 3600
$ninjaArgs = @()
for ($i = 0; $i -lt @($argv).Count; ++$i) {
    # `@($argv)` AND NOT `$argv` at every use: a one-element `Where-Object` result is a SCALAR string, and
    # `$scalar[0]` is its first CHARACTER -- which is how a first draft of this fix passed `a` to ninja for the
    # target `akseq_core` instead of the name. Caught by running it, which is the only reason it is written down.
    $arg = [string]@($argv)[$i]
    switch -Regex ($arg) {
        '^-BuildDir$' { $buildDir = [string]@($argv)[++$i]; continue }
        '^-TimeoutSeconds$' { $timeoutSeconds = [int]@($argv)[++$i]; continue }
        default { $ninjaArgs += $arg }
    }
}

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot

. (Join-Path $PSScriptRoot 'devshell.ps1') *> $null

$mutex = New-Object System.Threading.Mutex($false, 'Global\8CetraNinjaBuild')
$held = $false
try {
    $held = $mutex.WaitOne([TimeSpan]::FromSeconds($timeoutSeconds))
    if (-not $held) {
        Write-Host "ninja_locked: could not take the build lock within $timeoutSeconds s" -ForegroundColor Red
        exit 5
    }
    $tree = if ([System.IO.Path]::IsPathRooted($buildDir)) { $buildDir } else { Join-Path $root $buildDir }
    Write-Host "ninja_locked: lock held; ninja -C $buildDir $($ninjaArgs -join ' ')"
    & ninja -C $tree @ninjaArgs
    exit $LASTEXITCODE
}
finally {
    if ($held) { $mutex.ReleaseMutex() | Out-Null }
    $mutex.Dispose()
}
