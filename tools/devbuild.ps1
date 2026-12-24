# devbuild.ps1 - serialised builds/tests for the shared build-ui tree.
#
# WHY THIS EXISTS. Several agents work in this checkout at once (AGENTS.md: "This tree is shared").
# `ninja` has no build-directory lock, so two concurrent `cmake --build build-ui` runs can compile or
# link the same output at the same time and corrupt it or produce a phantom failure. This wrapper:
#   * loads the VS toolchain + Qt through tools/devshell.ps1 (in-process; no .cmd/.bat launcher);
#   * takes a cross-process mutex, so one build runs at a time and the rest queue;
#   * builds exactly the named target(s) and optionally runs the matching ctest names;
#   * propagates the real exit code.
#
# USAGE
#   pwsh -File tools\devbuild.ps1 -Target snes_sfx
#   pwsh -File tools\devbuild.ps1 -Target snes_sfx,ct_snes -Test "snes_sfx|ct_snes"
#   pwsh -File tools\devbuild.ps1 -Test "snes_sfx|snes_noise_clock" -TestOnly
#   pwsh -File tools\devbuild.ps1 -All                       # whole tree (do not run while the user's app runs)
#
# Do NOT build the `akseq-qt` / `akseq-verify` targets while the user's `akseq-qt.exe` is running: Windows
# holds the exe and the link fails with LNK1104. Test and tool targets are safe.
#
# Exit code: the build's (or the tests') exit code, 1 when the mutex is not acquired in time.

[CmdletBinding()]
param(
    [string[]]$Target = @(),
    [string]$Test = "",
    [switch]$TestOnly,
    [switch]$All,
    [int]$LockTimeoutMinutes = 60
)

$ErrorActionPreference = 'Stop'
# `pwsh -File ... -Target a,b` binds the whole "a,b" as ONE string (unlike an in-process call), so split
# it here; both spellings then mean the same two targets.
$Target = @($Target | ForEach-Object { $_ -split ',' } | Where-Object { $_ -ne '' })
$repo = Split-Path -Parent $PSScriptRoot
$buildDir = Join-Path $repo 'build-ui'
if (-not (Test-Path (Join-Path $buildDir 'build.ninja'))) {
    throw "no configured build tree at '$buildDir' (expected build-ui\build.ninja)"
}

. (Join-Path $repo 'tools\devshell.ps1') | Out-Null

$mutex = New-Object System.Threading.Mutex($false, 'Local\akseq-build-ui-lock')
$acquired = $false
try {
    $acquired = $mutex.WaitOne([TimeSpan]::FromMinutes($LockTimeoutMinutes))
    if (-not $acquired) { throw "could not acquire the build-ui lock within $LockTimeoutMinutes minute(s)" }

    $exit = 0
    if (-not $TestOnly) {
        $sw = [System.Diagnostics.Stopwatch]::StartNew()
        if ($All) {
            Write-Host "devbuild: cmake --build build-ui (all)"
            cmake --build $buildDir
            $exit = $LASTEXITCODE
        } elseif ($Target.Count -gt 0) {
            foreach ($t in $Target) {
                Write-Host "devbuild: cmake --build build-ui --target $t"
                cmake --build $buildDir --target $t
                if ($LASTEXITCODE -ne 0) { $exit = $LASTEXITCODE; break }
            }
        } else {
            Write-Host "devbuild: nothing to build (pass -Target, -All, or -TestOnly)"
        }
        $sw.Stop()
        Write-Host ("devbuild: build finished in {0:N1}s, exit {1}" -f $sw.Elapsed.TotalSeconds, $exit)
        if ($exit -ne 0) { exit $exit }

        if ($All -or ($Target -contains 'akseq-qt')) {
            $qtExe = Join-Path $buildDir 'ui\akseq-qt.exe'
            if (Test-Path -LiteralPath $qtExe) {
                try {
                    & icacls $qtExe /setintegritylevel M 2>&1 | Out-Null
                    $global:LASTEXITCODE = 0
                } catch {}
            }
        }
    }

    if ($Test -ne "") {
        $sw = [System.Diagnostics.Stopwatch]::StartNew()
        Write-Host "devbuild: ctest --test-dir build-ui -R '$Test' --output-on-failure"
        ctest --test-dir $buildDir -R $Test --output-on-failure
        $exit = $LASTEXITCODE
        $sw.Stop()
        Write-Host ("devbuild: ctest finished in {0:N1}s, exit {1}" -f $sw.Elapsed.TotalSeconds, $exit)
        exit $exit
    }
} finally {
    if ($acquired) { $mutex.ReleaseMutex() | Out-Null }
    $mutex.Dispose()
}
