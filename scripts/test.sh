#!/bin/sh
# Checks the EQ, crossfader, fader curve and limiter with numbers. No hardware needed.
set -e
cd "$(dirname "$0")/.."
mkdir -p build
clang -O2 -Wall tests/dsp_test.c -o build/dsp_test
build/dsp_test
