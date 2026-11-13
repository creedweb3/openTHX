@echo off
rem Build the openTHX engine and test tools with llvm-mingw (clang, static).
rem Usage: build.cmd [path\to\llvm-mingw\bin]
setlocal
set BIN=%~1
if "%BIN%"=="" set BIN=%USERPROFILE%\Tools\llvm-mingw\bin
set CXX="%BIN%\clang++.exe" -O2 -std=c++17 -Wall -Wno-multichar -static
set LIBS=-lole32 -loleaut32 -luuid -lpropsys -ladvapi32 -lbcrypt
cd /d "%~dp0"
rem The engine: the platform-neutral core plus the Windows backend.
set CORE=core\engine.cpp core\control.cpp core\settings.cpp core\razer.cpp core\util.cpp
%CXX% -o openthx-engine.exe windows\main.cpp %CORE% thx_apo.cpp %LIBS% -lws2_32 -lmmdevapi -lversion -lgdiplus -lgdi32 -lshell32 || exit /b 1
rem The logon entry: starts the engine without a console window.
%CXX% -municode -mwindows -o openthx-background.exe windows\background.cpp || exit /b 1
%CXX% -o test_offline.exe test_offline.cpp thx_apo.cpp %LIBS% || exit /b 1
%CXX% -o test_multi.exe test_multi.cpp thx_apo.cpp %LIBS% || exit /b 1
%CXX% -o test_switch.exe test_switch.cpp %CORE% thx_apo.cpp %LIBS% -lws2_32 || exit /b 1
%CXX% -o test_speed.exe test_speed.cpp %CORE% -lws2_32 || exit /b 1
rem THX host for Linux: runs under Wine and serves the engine's ThxRemote.
%CXX% -o openthx-thxhost.exe wine\thxhost.cpp thx_apo.cpp %LIBS% -lbcrypt || exit /b 1
%CXX% -o test_presets.exe test_presets.cpp %LIBS% || exit /b 1
%CXX% -Icore -o ..\host\mkpreset.exe ..\host\mkpreset.cpp || exit /b 1
rem Helpers the app runs: VB-Cable 7.1 setup.
%CXX% -municode -o ..\host\cable_channels.exe ..\host\cable_channels.cpp -lole32 -luuid || exit /b 1
echo built
