#!/bin/sh
# Build the macOS engine with clang (Xcode command line tools). The THX host
# (openthx-thxhost.exe, run under Wine) is built on Windows by engine/build.cmd.
set -e
cd "$(dirname "$0")"
CXX="${CXX:-clang++} -O2 -std=c++17 -Wall -Wno-multichar -Wno-comment -I.."
CORE="../core/engine.cpp ../core/control.cpp ../core/settings.cpp ../core/razer.cpp ../core/util.cpp"
FRAMEWORKS="-framework CoreAudio -framework AudioToolbox -framework AudioUnit -framework CoreFoundation -framework Foundation"
$CXX -fobjc-arc -c ca_backend.mm -o ca_backend.o
$CXX -o openthx-engine main.cpp ca_backend.o ../linux/tap.cpp ../linux/thx_remote.cpp $CORE $FRAMEWORKS -lpthread
$CXX -o test_offline_remote ../linux/test_offline_remote.cpp ../linux/thx_remote.cpp
$CXX -o test_speed ../test_speed.cpp $CORE -lpthread
echo built
