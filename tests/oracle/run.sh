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
    output="../../build/oracle/$mode"
    "${CXX:-c++}" -std=c++20 -Wall -Wextra -Wpedantic -Werror -Wconversion -Wsign-conversion \
        -Wshadow -Wold-style-cast -Wnon-virtual-dtor -Woverloaded-virtual -ffp-contract=off \
        "$@" oracle.cpp selftest.cpp -o "$output"
    LC_ALL=C "$output"
    LC_ALL=lt_LT.UTF-8 "$output"
done
