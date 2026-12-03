#!/bin/sh
# Start the game (Linux build: cmake -S . -B build-linux -G Ninja -DCMAKE_C_COMPILER=clang)
cd "$(dirname "$0")" || exit 1
exec ./build-linux/persona1 "$@"
