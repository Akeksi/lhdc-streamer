@echo off
taskkill /f /im lhdc_streamer.exe >nul 2>&1
taskkill /f /im lhdc_streamer_v3.exe >nul 2>&1
echo LHDC streamer stopped.
timeout /t 2 >nul
