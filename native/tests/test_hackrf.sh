#!/bin/sh
# The HackRF source of the application against a simulated radio.
cd "$(dirname "$0")/../.." || exit 1
mkdir -p build/host
g++ -std=c++17 -Wall -Wextra -O3 -ffast-math -Inative/core -Iapp/src/main/cpp -Inative/third_party/hackrf -Inative/third_party/libusb \
    native/core/dsp.cpp app/src/main/cpp/hackrf_source.cpp native/tests/hackrf_test.cpp -o build/host/hackrf_test -pthread && build/host/hackrf_test
