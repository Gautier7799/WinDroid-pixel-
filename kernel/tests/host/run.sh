#!/bin/sh
# The checks that need neither the kernel nor a phone: a computer's compiler is enough.
set -eu
here=$(dirname "$0")
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
for src in "$here"/*_test.cpp; do
    name=$(basename "$src" .cpp)
    c++ -std=c++20 -O1 -Wall -Wextra -Werror -o "$out/$name" "$src"
    "$out/$name"
done
