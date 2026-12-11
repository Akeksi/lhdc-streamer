@echo off
rem Builds lhdc_streamer.exe with MinGW-w64 + CMake and copies it next to the launchers (one folder up).
cd /d "%~dp0"
cmake -S . -B build -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release || exit /b 1
cmake --build build -j || exit /b 1
copy /y build\lhdc_streamer.exe ..\lhdc_streamer.exe
echo Built ..\lhdc_streamer.exe
