@echo off
title Build Shenmue Recompiled
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\build.ps1"
echo.
pause
