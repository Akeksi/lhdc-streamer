@echo off
cd /d "%~dp0"
lhdc_streamer.exe --send "anc on"
timeout /t 3 >nul
