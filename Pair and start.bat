@echo off
cd /d "%~dp0"
taskkill /f /im lhdc_streamer.exe >/dev/null 2>&1
echo Put your headphones in pairing mode now.
echo When the search ends, press the number of your headphones (1-9).
powershell -NoProfile -ExecutionPolicy Bypass -Command "& .\lhdc_streamer.exe --pair 2>&1 | Tee-Object -FilePath run_log.txt"
pause
