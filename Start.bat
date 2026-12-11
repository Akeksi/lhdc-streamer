@echo off
cd /d "%~dp0"
taskkill /f /im lhdc_streamer.exe >/dev/null 2>&1
powershell -NoProfile -ExecutionPolicy Bypass -Command "& .\lhdc_streamer.exe 2>&1 | Tee-Object -FilePath run_log.txt"
pause
