# Build tools/gc_render.cpp into build-ui/tools/gc_render.exe.
#
# WHY A SCRIPT INSTEAD OF A CMAKE TARGET. This is a measurement tool used beside the build (a reference recording
# vs the shipping engine), not a shipped program; it links the product build tree's libraries exactly like the
# existing scratch probes so it sounds what the application sounds. If it ever becomes a shipped tool, promote it
# to CMake and delete this script.
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
. (Join-Path $repo 'tools\devshell.ps1') | Out-Null
$obj = Join-Path $repo 'build-ui\tools'
New-Item -ItemType Directory -Force -Path $obj | Out-Null
$inc = Join-Path $repo 'core\include'
$flags = @('/nologo', '/W4', '/permissive-', '/std:c++20', '/EHsc', '/O2', '/MD', '/I', $inc)
$libs = @((Join-Path $repo 'build-ui\core\akseq_core.lib'),
          (Join-Path $repo 'build-ui\core\src\chip\akseq_chip.lib'),
          (Join-Path $repo 'build-ui\_deps\zstd-build\lib\zstd_static.lib'))
& cl.exe @flags "/Fo$obj\\gc_render" "/Fd$obj\\gc_render.pdb" "/Fe$obj\\gc_render.exe" "$repo\tools\gc_render.cpp" $libs
exit $LASTEXITCODE
