@echo off
REM ---------------------------------------------------------------------------------------------
REM  run-cetra.cmd - build the CURRENT sources and run THAT binary. Nothing else.
REM
REM  WHY THIS EXISTS. This workspace has many build\ directories and several akseq.exe files in
REM  them, some of them a day old. On 2026-10-07 a running copy from build\ was reported as "the app
REM  is playing choir over Cosmo Canyon" while the fix for exactly that was already in the tree - the
REM  user was running a stale executable, not a broken fix.
REM
REM  So: never launch a build\ output by hand. Run this. It rebuilds only what changed, and it
REM  refuses to launch anything if the build fails.
REM
REM  THE CANONICAL BINARY IS:  build-ui\ui\akseq-qt.exe
REM
REM  CHANGED at docs/17-qt-migration-plan.md phase Q7: this used to build and launch
REM  build-ui\app\akseq.exe, the raw Win32/GDI shell. That shell is RETIRED - app/ is no longer built
REM  by default - and the Qt 6 shell is the application now. This script points at it.
REM
REM  NOTE ON STYLE. This file uses `goto` labels rather than `if (...)` blocks on purpose: a
REM  parenthesis anywhere inside a block - including in a comment or an echo - terminates the block and
REM  cmd dies with a confusing message. Labels cannot have that failure.
REM
REM  Usage:  run-cetra.cmd                 opens the remembered or default FF7PSF folder
REM          run-cetra.cmd "C:\path\to\songs"
REM          run-cetra.cmd "C:\path\to\song.minipsf"
REM ---------------------------------------------------------------------------------------------

setlocal
set REPO=%~dp0
set BUILD=%REPO%build-ui
set EXE=%BUILD%\ui\akseq-qt.exe
set QTBIN=C:\Qt\6.12.0\win64_msvc2022_64\bin
set QTPREFIX=C:/Qt/6.12.0/win64_msvc2022_64

set VCVARS=C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat
set NINJA=C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe

if not exist "%VCVARS%" goto no_vcvars
if not exist "%QTBIN%" goto no_qt

set PATH=%QTBIN%;%PATH%
call "%VCVARS%" >nul 2>&1

REM Configure when needed. The test is not merely "is there a cache": build-ui already HAS a cache from
REM the Win32 era with Qt6_DIR-NOTFOUND baked in, so a cache-presence check would skip the configure and
REM then fail to build a target that was never generated. The real question is whether the akseq-qt
REM target exists in the generated build files.
set NEEDCONFIG=
if not exist "%BUILD%\CMakeCache.txt" set NEEDCONFIG=1
if not exist "%BUILD%\build.ninja" set NEEDCONFIG=1
if defined NEEDCONFIG goto configure
findstr /C:"akseq-qt" "%BUILD%\build.ninja" >nul 2>&1
if errorlevel 1 set NEEDCONFIG=1
if defined NEEDCONFIG goto configure
goto build

:configure
echo run-cetra: configuring %BUILD% for the Qt shell ...
cmake -S "%REPO%." -B "%BUILD%" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=%QTPREFIX% -DAKSEQ_FIXTURE_DIR=FF7PSF
if errorlevel 1 goto config_failed

:build
echo run-cetra: building %BUILD% ...
"%NINJA%" -C "%BUILD%" akseq-qt
if errorlevel 1 goto build_failed

if not exist "%EXE%" goto exe_missing

echo run-cetra: launching %EXE%
for %%F in ("%EXE%") do echo run-cetra: built %%~tF

if "%~1"=="" goto launch_bare
if exist "%~1\" goto launch_folder
goto launch_song

:launch_bare
start "" "%EXE%"
goto done

:launch_folder
start "" "%EXE%" --folder "%~1"
goto done

:launch_song
start "" "%EXE%" "%~1"
goto done

:no_vcvars
echo run-cetra: cannot find vcvars64.bat at "%VCVARS%"
echo run-cetra: edit this script if Visual Studio lives somewhere else.
exit /b 1

:no_qt
echo run-cetra: cannot find Qt at "%QTBIN%"
echo run-cetra: the Qt shell needs the kit on PATH at run time. Edit QTBIN in this script.
exit /b 1

:config_failed
echo run-cetra: CONFIGURE FAILED - nothing to launch.
echo run-cetra: if Qt is not at %QTPREFIX%, edit QTPREFIX in this script.
exit /b 1

:build_failed
echo run-cetra: BUILD FAILED - not launching anything.
echo run-cetra: the binary in %BUILD% is NOT current; do not run it.
exit /b 1

:exe_missing
echo run-cetra: build succeeded but "%EXE%" is missing.
exit /b 1

:done
endlocal
