#!/bin/bash
set -e; h=$(cd "$(dirname "$0")" && pwd); d=$(mktemp -d); trap 'rm -rf "$d"' EXIT
for s in address,undefined thread; do c++ -std=c++17 -g -O1 -Wall -fsanitize=$s "$h/call_test.cpp" -o "$d/t"; "$d/t"; done
