#!/bin/sh
# Build the native Linux pieces. openthx-thxhost.exe (the Wine side) is built
# on Windows by engine/build.cmd.
set -e
cd "$(dirname "$0")"
CXX="${CXX:-g++} -O2 -std=c++17 -Wall -Wno-multichar"
$CXX -o test_offline_remote test_offline_remote.cpp thx_remote.cpp
echo built
