@echo off
rem Mirror Styles installer: finds LMB / VODKA installs and copies the mod files.
rem The script it runs is installer\install.ps1 (plain text, you can read it).
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0installer\install.ps1" %*
