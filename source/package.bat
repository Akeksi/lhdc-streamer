@echo off
setlocal
rem Builds lhdc_streamer.exe, a clean portable ZIP, and the Windows Setup installer in ..\dist\
cd /d "%~dp0"

set VERSION=0.9.4
set DIST=..\dist
set "BUILD=..\build\release"

echo [1/3] Building lhdc_streamer.exe...
cmake -S . -B "%BUILD%" -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release || exit /b 1
cmake --build "%BUILD%" -j || exit /b 1
for %%F in ("%BUILD%\lhdc_streamer.exe") do set "APP_BINARY=%%~fF"

echo [2/3] Creating portable ZIP...
if not exist "%DIST%" mkdir "%DIST%"
powershell -NoProfile -ExecutionPolicy RemoteSigned -File "%~dp0package-portable.ps1" -Executable "%APP_BINARY%" -Destination "%DIST%\lhdc-streamer-v%VERSION%-portable.zip" || exit /b 1

echo [3/3] Building Windows Installer (Inno Setup)...
set ISCC=
if exist "%LOCALAPPDATA%\Programs\Inno Setup 6\ISCC.exe" set "ISCC=%LOCALAPPDATA%\Programs\Inno Setup 6\ISCC.exe"
if exist "%ProgramFiles(x86)%\Inno Setup 6\ISCC.exe" set "ISCC=%ProgramFiles(x86)%\Inno Setup 6\ISCC.exe"
if exist "%ProgramFiles%\Inno Setup 6\ISCC.exe" set "ISCC=%ProgramFiles%\Inno Setup 6\ISCC.exe"
if "%ISCC%"=="" (
    echo WARNING: Inno Setup 6 not found. Install with: winget install -e --id JRSoftware.InnoSetup --scope user
    exit /b 1
)
"%ISCC%" "/DMyAppBinary=%APP_BINARY%" "installer\lhdc_streamer.iss" || exit /b 1

echo.
echo All release packages built in %DIST%:
dir /b "%DIST%"
endlocal
