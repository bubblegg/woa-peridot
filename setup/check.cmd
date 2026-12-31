@echo off
rem Double-click: checks the setup and leaves the window open
powershell -NoProfile -Command "Start-Process powershell -Verb RunAs -ArgumentList '-NoProfile -NoExit -ExecutionPolicy Bypass -File \"%~dp0check.ps1\"'"
