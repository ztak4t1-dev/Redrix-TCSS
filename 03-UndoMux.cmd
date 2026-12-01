@echo off
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0Setup.ps1" -Action UndoMux
set "setupExit=%errorlevel%"
pause
exit /b %setupExit%
