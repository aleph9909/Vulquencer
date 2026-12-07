#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p build
extra=()
if [[ "${1:-}" == --sanitize ]]; then
    extra=(-fsanitize=address,undefined -fno-omit-frame-pointer)
fi
"${CXX:-g++}" -std=c++17 -O1 -g -Wall -Wextra -Werror -pthread "${extra[@]}" \
    -Ivendor -Isrc -Wl,--wrap=open,--wrap=ioctl,--wrap=write,--wrap=close,--wrap=dladdr \
    -o build/tests tests/test.cpp src/plugin.cpp
build/tests
python3 tools/skin.py build/test-skin
python3 tests/skin_test.py build/test-skin
