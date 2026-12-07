#!/bin/sh
# Builds and installs OpenRTM-aist (C++) on omniORB from source, for CI and
# for local testing of librtmc.
#
#   ci/build-openrtm.sh <OpenRTM-aist commit> <install prefix>
#
# Needs: omniORB 4.3 dev packages and omniidl (Ubuntu: libomniorb4-dev
# omniidl omniorb-idl uuid-dev cmake g++ git).
set -eu
ref=$1
prefix=$2
src=${TMPDIR:-/tmp}/openrtm-src
rm -rf "$src"
git init -q "$src"
git -C "$src" fetch -q --depth 1 https://github.com/OpenRTM/OpenRTM-aist.git "$ref"
git -C "$src" checkout -q FETCH_HEAD
cmake -S "$src" -B "$src/build" -DCMAKE_BUILD_TYPE=Release \
  -DFLUENTBIT_ENABLE=OFF -DSSL_ENABLE=OFF -DOBSERVER_ENABLE=OFF \
  -DEXAMPLES_ENABLE=OFF -DCMAKE_INSTALL_PREFIX="$prefix"
cmake --build "$src/build" -j"$(nproc)"
cmake --install "$src/build"
