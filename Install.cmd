@echo off
rem Opens the installer window
start "" powershell.exe -NoProfile -ExecutionPolicy Bypass -STA -WindowStyle Hidden -File "%~dp0installer\window.ps1" %*
