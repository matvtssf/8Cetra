# Builds the icon workbench's two helpers (icon_dump, svg_render) with the same MSVC + Qt kit the
# app uses. Repeatable: run any time ui/icons.cpp changes and the references must be re-rendered.
#
#   powershell -ExecutionPolicy Bypass -File tools/icon_workbench/build_helpers.ps1
#
# After it succeeds, render the references (no window is opened; the Qt runtime is deployed):
#   tools\icon_workbench\build\icon_dump.exe tools\icon_workbench\reference

$ErrorActionPreference = "Stop"

$vcvars = "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat"
if (-not (Test-Path $vcvars)) { throw "vcvars64.bat not found at $vcvars" }

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$workbench = Join-Path $repoRoot "tools\icon_workbench"
$buildDir = Join-Path $workbench "build"
Remove-Item -Recurse -Force $buildDir -ErrorAction SilentlyContinue

# One line, handed to cmd /c. It begins with `call`, not a quote, so cmd's outer-quote stripping
# does not eat the quoted paths inside it.
$line = ('call "{0}" >nul && cmake -S "{1}" -B "{2}" -G Ninja ' +
         '-DCMAKE_PREFIX_PATH=C:/Qt/6.12.0/win64_msvc2022_64 -DCMAKE_BUILD_TYPE=Release ' +
         '&& cmake --build "{2}"') -f $vcvars, $workbench, $buildDir
cmd /c $line
if ($LASTEXITCODE -ne 0) { throw "configure/build failed with exit code $LASTEXITCODE" }

# Deploy the Qt runtime beside the helpers so they run without the Qt bin directory on PATH —
# svg_render.exe is spawned by icon_workbench.py, which must not depend on the user's shell setup.
$windeployqt = "C:\Qt\6.12.0\win64_msvc2022_64\bin\windeployqt.exe"
if (-not (Test-Path $windeployqt)) { throw "windeployqt not found at $windeployqt" }
& $windeployqt --release --no-compiler-runtime --no-translations `
  (Join-Path $buildDir "icon_dump.exe") (Join-Path $buildDir "svg_render.exe") | Out-Null
if ($LASTEXITCODE -ne 0) { throw "windeployqt failed with exit code $LASTEXITCODE" }

Write-Host "OK: $buildDir\icon_dump.exe, $buildDir\svg_render.exe (Qt runtime deployed)"
exit 0
