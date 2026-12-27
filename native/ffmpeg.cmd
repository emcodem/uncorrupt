@echo off
rem Starts ffmpeg.sh with Visual Studio's compiler in the bash of Git for Windows. NASM: folder of nasm.exe, if it is not in PATH.
setlocal
set "PATH=%PATH%;%ProgramFiles(x86)%\Microsoft Visual Studio\Installer"
for /f "usebackq delims=" %%i in (`vswhere -latest -products * -property installationPath`) do set VS=%%i
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
set BASH=
rem git.exe is in cmd or mingw64\bin of its folder, bash.exe in bin
for /f "delims=" %%i in ('where git') do for %%j in ("%%~dpi..\bin\bash.exe" "%%~dpi..\..\bin\bash.exe") do if not defined BASH if exist %%j set "BASH=%%~fj"
if not defined BASH echo Git for Windows is missing & exit /b 1
"%BASH%" "%~dp0ffmpeg.sh"
