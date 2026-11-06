# Run every headless check the Qt shell exposes, and report a compact verdict.
#
# WHY THIS EXISTS. AGENTS.md shows the round-by-round cost of checking these one at a time by hand: a flag that
# was never run looks exactly like a flag that passed. This script runs them all, prints the exit code of each,
# and greps for FAIL lines, so "all seven exit 0 with no FAIL" is one command's output rather than an
# impression. It never launches the GUI through a .cmd (the user's own rule) and never kills a running
# akseq-qt.
#
# USAGE:  pwsh -File tools/verify_checks.ps1 [-Song <path>] [-Exe <path>]
param(
    [string]$Song = 'FF7PSF\101 The Prelude.minipsf',
    [string]$Exe  = 'build-ui\ui\akseq-qt.exe'
)

$ErrorActionPreference = 'Continue'
$root = Split-Path -Parent $PSScriptRoot
Set-Location -LiteralPath $root

# THE TOOLCHAIN AND Qt'S DLLs. Without the Qt bin directory on PATH the exe starts and dies with a missing-DLL
# dialog, which in an unattended run looks like a crash of the feature under test.
. (Join-Path $PSScriptRoot 'devshell.ps1') *> $null

# A STALE SETTINGS FILE CAN FAIL A CHECK THAT IS NOT BROKEN (docs/30): a remembered scale is applied to the
# song, and the follow/fit checks then measure the restored view rather than a fresh one. Removed here so the
# battery measures the shipping defaults.
#
# AUDIT 04 S-04 (same class, this script): these are the USER'S files - one in the repository, one under
# %APPDATA% - and deleting them reset remembered state after every verification run. They are backed up and
# restored in a `finally` around the whole battery, including on a failing `exit`.
$settingsBackup = @()
foreach ($candidate in @('akseq-settings.txt', (Join-Path $env:APPDATA '8Cetra\settings.txt'))) {
    $copy = $null
    if (Test-Path -LiteralPath $candidate) {
        $copy = Join-Path $root ('scratch\verify-settings-' + [IO.Path]::GetFileName($candidate) + '-' + [IO.Path]::GetRandomFileName())
        New-Item -ItemType Directory -Force -Path (Split-Path -Parent $copy) | Out-Null
        Copy-Item -LiteralPath $candidate -Destination $copy -Force
        Remove-Item -LiteralPath $candidate -Force
    }
    $settingsBackup += @{ Path = $candidate; Copy = $copy }
}

try {

$checks = @(
    @{ Name = 'selftest-ui';        Args = @('--selftest-ui', $Song) },
    @{ Name = 'selftest-transport'; Args = @('--selftest-transport', $Song) },
    @{ Name = 'selftest-edit';      Args = @('--selftest-edit', $Song) },
    @{ Name = 'mml-click';          Args = @('--mml-click', $Song) },
    @{ Name = 'mml-spans';          Args = @('--mml-spans', $Song) },
    @{ Name = 'ui-strings-en';      Args = @('--ui-strings', '--locale', 'en', $Song) },
    @{ Name = 'ui-strings-ja';      Args = @('--ui-strings', '--locale', 'ja', $Song) }
)

$overall = 0
foreach ($check in $checks) {
    $log = Join-Path $root ('scratch\verify-' + $check.Name + '.txt')
    # THE SONG PATH IS QUOTED BY HAND, and the process is started with its streams REDIRECTED TO FILES.
    #
    # Both halves are load-bearing and both cost a round to learn:
    #   * `& $Exe @args` inside a SCRIPT captures nothing from this GUI-subsystem executable, so every check
    #     reported an empty log and a blank exit code while the app was running perfectly;
    #   * `Start-Process -ArgumentList @('--flag', $Song)` splits a path containing spaces into two arguments,
    #     so the app started with NO SONG and the check measured the empty state (docs/26 records the same trap).
    $quoted = @($check.Args | ForEach-Object { if ($_ -match '\s') { '"' + $_ + '"' } else { $_ } })
    $errLog = $log + '.err'
    $proc = Start-Process -FilePath (Join-Path $root $Exe) -ArgumentList $quoted -Wait -NoNewWindow -PassThru `
                          -RedirectStandardOutput $log -RedirectStandardError $errLog
    $code = $proc.ExitCode
    $out = @(Get-Content -LiteralPath $log -ErrorAction SilentlyContinue)
    $out | Out-File -LiteralPath $log -Encoding utf8
    # CASE-SENSITIVE, deliberately: the strings checks print every catalog KEY, and since the .8CT round the
    # table has carried `io.project.openFailed` / `saveFailed` — a case-insensitive 'FAIL' matches those key
    # names and turned a 331-of-331 PASS run into an OVERALL FAIL (measured 2026-11-05). The verdict lines
    # themselves shout uppercase 'FAIL:'.
    $fails = @($out | Select-String -Pattern 'FAIL' -SimpleMatch -CaseSensitive)
    if ($code -ne 0 -or $fails.Count -gt 0) { $overall = 1 }
    Write-Host ("{0,-20} exit={1} lines={2} FAIL={3}" -f $check.Name, $code, @($out).Count, $fails.Count)
    foreach ($f in $fails | Select-Object -First 6) { Write-Host ("      " + $f.Line) }
    # The UI-strings check carries its own count: "45 of 45 resolved PASS" is the fact, not the exit code.
    if ($check.Name -like 'ui-strings*') {
        foreach ($line in $out | Select-String -Pattern 'resolved' | Select-Object -First 2) {
            Write-Host ("      " + $line.Line)
        }
    }
}

Write-Host ""
Write-Host ("OVERALL: " + $(if ($overall -eq 0) { 'PASS - every check exited 0 with no FAIL' } else { 'FAIL - see the lines above' }))
exit $overall
} finally {
    # AUDIT 04 S-04: restore the settings exactly as found, on every exit path.
    foreach ($s in $settingsBackup) {
        if ($s.Copy -and (Test-Path -LiteralPath $s.Copy)) {
            $dir = Split-Path -Parent $s.Path
            if ($dir) { New-Item -ItemType Directory -Force -Path $dir | Out-Null }
            Copy-Item -LiteralPath $s.Copy -Destination $s.Path -Force
            Remove-Item -LiteralPath $s.Copy -Force -ErrorAction SilentlyContinue
        } else {
            Remove-Item -LiteralPath $s.Path -Force -ErrorAction SilentlyContinue
        }
    }
}
