#!/bin/sh
# Use the host OpenSSL implementation to check wire compatibility with ring.
set -eu
cd "$(dirname "$0")/.."
prefix=${OPENSSL_PREFIX:-/opt/homebrew/opt/openssl@3}
work=$(mktemp -d)
work=$(cd "$work" && pwd)
trap 'rm -rf "$work"' EXIT
"${CXX:-c++}" -std=c++20 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -Iinclude -I../aura-core/include -I"$prefix/include" tests/secure_air_host.cpp source/backdrop_fx_loader.cpp \
  -L"$prefix/lib" -lcrypto -o "$work/secure-air-host"
mkdir "$work/sd"
(cd "$work/sd" && touch .fixture && "$work/secure-air-host" --test-files)
export AURA_SECURE_FIXTURE="$work/secure-air-host"
cd ../workbench
cargo test --locked --offline -p aura-lens-ops --lib -- console_saves::secure::tests::receiver_interop --ignored
