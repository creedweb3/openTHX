@echo off
rem Build the openTHX engine and test tools with llvm-mingw (clang, static).
rem Usage: build.cmd [path\to\llvm-mingw\bin]
setlocal
set BIN=%~1
if "%BIN%"=="" set BIN=%USERPROFILE%\Tools\llvm-mingw\bin
set CXX="%BIN%\clang++.exe" -O2 -std=c++17 -Wall -Wno-multichar -static
set LIBS=-lole32 -loleaut32 -luuid -lpropsys -ladvapi32
cd /d "%~dp0"
%CXX% -o openthx-engine.exe main_windows.cpp thx_apo.cpp %LIBS% -lws2_32 -lmmdevapi -lversion || exit /b 1
%CXX% -o test_offline.exe test_offline.cpp thx_apo.cpp %LIBS% || exit /b 1
%CXX% -o test_multi.exe test_multi.cpp thx_apo.cpp %LIBS% || exit /b 1
%CXX% -o test_presets.exe test_presets.cpp %LIBS% || exit /b 1
%CXX% -I. -o ..\host\mkpreset.exe ..\host\mkpreset.cpp || exit /b 1
rem Helpers the app runs: VB-Cable 7.1 setup.
%CXX% -municode -o ..\host\cable_channels.exe ..\host\cable_channels.cpp -lole32 -luuid || exit /b 1
echo built
