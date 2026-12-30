@echo off
title Check my disc
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\check-disc.ps1" -Path "%~1"
echo.
pause
