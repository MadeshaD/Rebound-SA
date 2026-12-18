#!/usr/bin/env bash
set -euo pipefail
export ALSOFT_DRIVERS=null
cd "$(dirname "$0")"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
for test in *_test.cpp; do
    flags=()
    case "$test" in
      *steam*|static_water*)
        if [[ -z "${PHONON_DIR:-}" ]]; then echo "SKIP $test (set PHONON_DIR for the native SDK)"; continue; fi
        flags+=("-L$PHONON_DIR" "-Wl,-rpath,$PHONON_DIR" -lphonon -ldl);;
      external_openal*) flags+=(-ldl);;
    esac
    "${CXX:-g++}" -std=c++17 -Wall -Wextra -Werror -O2 ${CXXFLAGS:-} "$test" "${flags[@]}" -o "$tmp/test"
    "$tmp/test"
    echo "PASS $test"
done
