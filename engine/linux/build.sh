#!/bin/sh
# Build the native Linux pieces. openthx-thxhost.exe (the Wine side) is built
# on Windows by engine/build.cmd.
set -e
cd "$(dirname "$0")"
CXX="${CXX:-g++} -O2 -std=c++17 -Wall -Wno-multichar -Wno-comment"
CORE="../core/engine.cpp ../core/control.cpp ../core/settings.cpp ../core/razer.cpp ../core/util.cpp"
$CXX -o test_offline_remote test_offline_remote.cpp thx_remote.cpp
$CXX -o test_l2 test_l2.cpp tap.cpp thx_remote.cpp $CORE
$CXX -I.. -o test_speed ../test_speed.cpp $CORE -lpthread
$CXX $(pkg-config --cflags libpipewire-0.3) -o openthx-engine main.cpp pw_backend.cpp tap.cpp thx_remote.cpp $CORE \
    $(pkg-config --libs libpipewire-0.3) -lpthread
$CXX -o test_mfx test_mfx.cpp thx_remote.cpp
$CXX -o test_stuck test_stuck.cpp
$CXX $(pkg-config --cflags libpipewire-0.3) -o test_queue test_queue.cpp pw_backend.cpp tap.cpp thx_remote.cpp $CORE \
    $(pkg-config --libs libpipewire-0.3) -lpthread
$CXX $(pkg-config --cflags libpipewire-0.3) -o test_pw test_pw.cpp $(pkg-config --libs libpipewire-0.3)
echo built
