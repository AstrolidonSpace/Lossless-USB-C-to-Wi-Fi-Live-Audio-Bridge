@echo off
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0build_pio.ps1" %*
exit /b %ERRORLEVEL%
