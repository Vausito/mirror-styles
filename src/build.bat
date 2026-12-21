@echo off
rem Builds mirror.asi with Visual Studio 2022 (x64). Run from any folder.
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
cd /d "%~dp0"
cl /nologo /O2 /EHa /LD /MT mirror.cpp /Fe:mirror.asi kernel32.lib
del mirror.obj mirror.exp mirror.lib 2>nul
