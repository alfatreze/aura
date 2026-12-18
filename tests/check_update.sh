#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
prefix=${OPENSSL_PREFIX:-/opt/homebrew/opt/openssl@3}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
python3 updater/package.py --header "$work/devkey.hpp"
"${CXX:-c++}" -std=c++20 -Wall -Wextra -Werror -fsanitize=address,undefined \
 -I"$work" -Iinclude -I../aura-core/include -I"$prefix/include" tests/update_test.cpp source/update.cpp source/cia_installer.cpp source/logger.cpp source/profile_store.cpp \
 -L"$prefix/lib" -lcrypto -o "$work/update-test"
pkg="$PWD/Aura.aup"
if [ ! -f "$pkg" ]; then pkg="$PWD/../workbench/packs/ds/Aura.aup"; fi
cp "$pkg" "$work/Aura.aup"
packager="$PWD/updater/package.py"
cd "$work"
python3 "$packager" --verify
if python3 "$packager" --verify --build 0 >/dev/null 2>&1; then
    echo "Expected release metadata mismatch to fail" >&2
    exit 1
fi
./update-test Aura.aup
