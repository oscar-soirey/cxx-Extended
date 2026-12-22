#!/usr/bin/env bash
# Kept for compatibility: builds cxxe with gcc when no path is given, then runs
# the whole suite.
#   Tests/SelfHost/run.sh [path/to/cxxe]
set -eu
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
CXXE="${1:-}"
if [ -z "$CXXE" ]; then
    WORK="$(mktemp -d)"
    trap 'rm -rf "$WORK"' EXIT
    CXXE="$WORK/cxxe"
    find "$ROOT/Compiler/Src" -name '*.c' -exec gcc -std=c11 -O2 -Wall -Wextra -I"$ROOT/Compiler/Src" {} + -o "$CXXE"
fi
python3 "$ROOT/Tests/run_tests.py" --cxxe "$CXXE"
