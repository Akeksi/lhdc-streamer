@echo off
cd /d "%~dp0"
rem Runs the streamer with a tray icon and no window. Right-click the headphones icon for the menu.
start "" lhdc_streamer.exe --tray
