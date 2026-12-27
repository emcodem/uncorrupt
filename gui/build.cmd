@echo off
rem Builds the window program and the command line in build_gui. FFMPEG: folder with FFmpeg's include and lib (and bin).
rem Default: our own build from native\ffmpeg.cmd, or else the downloaded package.
setlocal
if not defined FFMPEG if exist "%~dp0..\build_native\ffmpeg-windows\build.txt" set "FFMPEG=%~dp0..\build_native\ffmpeg-windows"
if not defined FFMPEG set "FFMPEG=%~dp0..\third_party\ffmpeg-n9.1"
set "PATH=%PATH%;%ProgramFiles(x86)%\Microsoft Visual Studio\Installer"
for /f "usebackq delims=" %%i in (`vswhere -latest -products * -property installationPath`) do set VS=%%i
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
for %%i in ("%FFMPEG%") do set "FFMPEG=%%~fi"
cmake -S "%~dp0.." -B "%~dp0..\build_gui" -G Ninja -DCMAKE_BUILD_TYPE=Release -DUNCORRUPT_MEDIA=ON -DUNCORRUPT_GUI=ON "-DUNCORRUPT_FFMPEG_DIR=%FFMPEG:\=/%" && cmake --build "%~dp0..\build_gui" --target uncorrupt-window uncorrupt-window-test uncorrupt
