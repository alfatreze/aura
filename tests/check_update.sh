#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
prefix=${OPENSSL_PREFIX:-/opt/homebrew/opt/openssl@3}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
python3 updater/package.py --header "$work/devkey.hpp"
"${CXX:-c++}" -std=c++20 -Wall -Wextra -Werror -fsanitize=address,undefined \
 -I"$work" -Iinclude -I../aura-core/include -I"$prefix/include" tests/update_test.cpp source/update.cpp \
 -L"$prefix/lib" -lcrypto -o "$work/update-test"
pkg="$PWD/Aura.aup"
(cd "$work" && ./update-test "$pkg")
