#!/bin/sh
# SPDX-License-Identifier: EUPL-1.2
set -eu
cd "$(dirname "$0")"
mkdir -p ../../build/oracle
for mode in dev asan; do
    set -- -O2
    if [ "$mode" = asan ]; then
        set -- -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
    fi
    for name in oracle corners; do
        selftest=selftest.cpp
        output="../../build/oracle/$mode"
        if [ "$name" = corners ]; then
            selftest=corners_selftest.cpp
            output="$output-corners"
        fi
        "${CXX:-c++}" -std=c++20 -Wall -Wextra -Wpedantic -Werror -Wconversion -Wsign-conversion \
            -Wshadow -Wold-style-cast -Wnon-virtual-dtor -Woverloaded-virtual -ffp-contract=off \
            "$@" "$name.cpp" "$selftest" -o "$output"
        LC_ALL=C "$output"
        LC_ALL=lt_LT.UTF-8 "$output"
    done
done
