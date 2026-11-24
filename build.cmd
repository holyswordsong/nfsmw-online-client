@echo off
setlocal
pushd "%~dp0"
if not exist build mkdir build
cl /nologo /LD /MT /EHsc /O2 /W4 /Fo"build\nfsmw-online.obj" src\nfsmw-online.cpp /link /MACHINE:X86 /OUT:"build\nfsmw-online.asi"
if errorlevel 1 exit /b 1
cl /nologo /LD /MT /EHsc /O2 /W4 /Fo"build\race-bots.obj" src\race-bots.cpp /link /MACHINE:X86 /OUT:"build\nfsmw-race-bots.asi" user32.lib crypt32.lib
if errorlevel 1 exit /b 1
popd
