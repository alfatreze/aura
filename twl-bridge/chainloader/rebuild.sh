#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Rebuild from source and compare with the committed images. Never overwrite them.
set -eu
cd "$(dirname "$0")"
if [ -z "${BLOCKSDS:-}" ]; then
    BLOCKSDS=/opt/wonderful/thirdparty/blocksds/core
    [ -d "$BLOCKSDS" ] || BLOCKSDS=/opt/blocksds/core
fi
root=$PWD
mkdir -p ../build
work=$(mktemp -d ../build/loader.XXXXXXXX)
trap 'rm -rf "$work"' EXIT
(
    git clone --quiet --depth 1 --branch v1.7.1 https://github.com/LNH-team/pico-loader.git "$work"
    cd "$work"
    test "$(git rev-parse HEAD)" = ad2055669b1d5e115d9261c83dc7be3e09a5f2b6
    git submodule update --init --depth 1 libs/libtwl
    test "$(git -C libs/libtwl rev-parse HEAD)" = 55ffbc9e45b27d44cfee4404caac5fda19d4b8cc
    git apply --check "$root/console-sd.patch"
    git apply "$root/console-sd.patch"
    make -j4 BLOCKSDS="$BLOCKSDS" LIBTWL=libs/libtwl loader7 loader9
    cmp picoLoader7.bin "$root/images/aura_sd7.bin"
    cmp picoLoader9_DSPICO.bin "$root/images/aura_sd9.bin"
)
shasum -a 256 -c SHA256SUMS
