# Put the MSVC toolchain on PATH for this PowerShell session, without invoking a .cmd or .bat.
#
# WHY THIS FILE EXISTS. The usual recipe is `call vcvars64.bat`, and the repository's
# run-cetra.cmd does exactly that. Both need a shell that can run batch files, and the user has
# asked - twice, after losing time to it - that nothing in this workspace be driven through a
# .cmd/.bat launcher, because a launcher that needs a human to click Run stalls an unattended
# session. Visual Studio ships a PowerShell module that does the same job in-process.
#
# USAGE (dot-source it, then the toolchain is on PATH for the rest of the session):
#
#     . C:\AI_Work\Akao_Sequencer\tools\devshell.ps1
#     cmake -S . -B build-work -G Ninja -DCMAKE_BUILD_TYPE=Release `
#           -DCMAKE_PREFIX_PATH=C:/Qt/6.12.0/msvc2022_64 -DAKSEQ_FIXTURE_DIR=FF7PSF
#     ninja -C build-work
#
# Configure once, then `ninja -C <dir>` for every incremental build. Ninja is on PATH after this.
# The Qt DLL directory is also added, which the application needs at run time.

# AUDIT 04 S-13: an error must stop the sequence rather than leaving the caller to notice a half-configured
# environment. (Dot-sourcing means this also sets the caller's policy; every caller in this repo wants Stop.)
$ErrorActionPreference = 'Stop'

$vsInstall = 'C:\Program Files\Microsoft Visual Studio\18\Community'
$devShell  = Join-Path $vsInstall 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll'

if (-not (Test-Path -LiteralPath $devShell)) {
    throw "Visual Studio dev shell module not found at '$devShell'. Install the 'Desktop development with C++' workload, or adjust `$vsInstall at the top of tools/devshell.ps1."
}

Import-Module $devShell -ErrorAction Stop
Enter-VsDevShell -VsInstallPath $vsInstall -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null

# Qt: needed to link (CMake finds it through -DCMAKE_PREFIX_PATH) and to run the GUI, which loads
# its DLLs from PATH. Kept out of the CMake cache so the cache stays portable.
foreach ($candidate in @('C:\Qt\6.12.0\win64_msvc2022_64\bin', 'C:\Qt\6.12.0\msvc2022_64\bin')) {
    if (Test-Path -LiteralPath $candidate) {
        $env:Path = "$candidate;$env:Path"
        break
    }
}

# ctest and ninja ship beside CMake inside Visual Studio, not on the system PATH.
$cmakeDir = Join-Path $vsInstall 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin'
$ninjaDir = Join-Path $vsInstall 'Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja'
foreach ($d in @($cmakeDir, $ninjaDir)) {
    if (Test-Path -LiteralPath $d) { $env:Path = "$d;$env:Path" }
}

Write-Host "devshell: cl  = $((Get-Command cl.exe    -ErrorAction SilentlyContinue).Source)"
Write-Host "devshell: cmake = $((Get-Command cmake.exe -ErrorAction SilentlyContinue).Source)"
Write-Host "devshell: ninja = $((Get-Command ninja.exe -ErrorAction SilentlyContinue).Source)"
Write-Host "devshell: ctest = $((Get-Command ctest.exe -ErrorAction SilentlyContinue).Source)"
