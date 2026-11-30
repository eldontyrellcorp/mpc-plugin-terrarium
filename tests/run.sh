#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Terrarium's tests (after python3 tools/build.py, or at least its native build):
#  1. the parameter list against tests/params.lock (projects keep parameter numbers)
#  2. the plugin through VST2 (tests/plugin_test.cpp): every program, the looper, hold, tap, a project
#  3. the SDK's host simulator at 44.1 and 48 kHz
# WAVS=dir: also writes every program, played with the test music, into dir
set -e
cd "$(dirname "$0")/.."
SDK=${SDK:-../mpc-plugin-builder-sdk}
mkdir -p build/tests
python3 tests/check_params.py
c++ -std=c++17 -O2 -I"$SDK/framework" tests/plugin_test.cpp -ldl -o build/tests/plugin_test
if [ -n "$WAVS" ]; then mkdir -p "$WAVS"; ./build/tests/plugin_test build/native/terrarium.so --wav-dir "$WAVS" | grep -v '^PASS'; fi
./build/tests/plugin_test build/native/terrarium.so | grep -v '^PASS' || true
./build/tests/plugin_test build/native/terrarium.so >/dev/null
"$SDK/.sdk-tools/host_sim" build/native/terrarium.so test --seconds 2 --wav build/test.wav | tail -1
"$SDK/.sdk-tools/host_sim" build/native/terrarium.so test --sr 48000 --seconds 1 | tail -1
