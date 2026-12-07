#!/usr/bin/env bash
# Prepares the Python side of interop/run.py, with Python on rustorb
# (rustorb's Python mapping and its omniORBpy compatibility package):
#
#   interop/prepare-python.sh RUSTORB_DIR OUT
#
# RUSTORB_DIR is a rustorb checkout; its Python module is built with cargo
# (target/release/lib_native.so, unless it is there already). rustorb-idl
# must be on the PATH (pip install rustorb-idl). In OUT:
#
#   OpenRTM-aist-Python, rtshell, rtctree   checkouts at the commits below
#   rustorb/                                rustorb's Python packages
#   stubs/                                  stubs of OpenRTM-aist-Python's IDL
#                                           and of the SimpleService example
#   rtctree-rustorb/                        rtctree with its stubs
#   python-path, rtshell-path               the PYTHONPATHs for run.py
set -euo pipefail

rustorb=$(cd "$1" && pwd)
mkdir -p "$2"
out=$(cd "$2" && pwd)

openrtm_ref=e1836dec17deea0437f8de7f48f5d6589779d3fb
rtshell_ref=d35459c947f1e2e1fecbfacde2e912184b869adb
rtctree_ref=9803b6b52d3c006bc30d45f07ae40cbe1bd615b4

# clone REPO REF DIR: a shallow checkout of REF in DIR (kept if there)
clone() {
  if [ ! -d "$3/.git" ]; then
    git init -q "$3"
    git -C "$3" fetch -q --depth 1 "https://github.com/OpenRTM/$1.git" "$2"
    git -C "$3" checkout -q FETCH_HEAD
  fi
}
clone OpenRTM-aist-Python "$openrtm_ref" "$out/OpenRTM-aist-Python"
clone rtshell "$rtshell_ref" "$out/rtshell"
clone rtctree "$rtctree_ref" "$out/rtctree"

if [ ! -e "$rustorb/target/release/lib_native.so" ]; then
  PYO3_BUILD_EXTENSION_MODULE=1 cargo build --release --locked -p rustorb-python \
    --manifest-path "$rustorb/Cargo.toml"
fi
rm -rf "$out/rustorb" "$out/stubs" "$out/rtctree-rustorb"
mkdir -p "$out/rustorb" "$out/stubs" "$out/rtctree-rustorb"
cp -r "$rustorb/python/rustorb" "$out/rustorb/"
rm -rf "$out"/rustorb/rustorb/_native* "$out"/rustorb/rustorb/__pycache__
cp "$rustorb/target/release/lib_native.so" "$out/rustorb/rustorb/_native.abi3.so"
# "from omniORB import CORBA" ... on rustorb
cp -r "$rustorb/python/omniorb-compat/." "$out/rustorb/"

src=$out/OpenRTM-aist-Python/OpenRTM_aist
rustorb-idl -bpython -C "$out/stubs" -I"$src/RTM_IDL" "$src"/RTM_IDL/*.idl \
  "$src/ext/sdo/observer/ComponentObserver_OpenRTM.idl" \
  "$src/ext/fsm4rtc_observer/ComponentObserver.idl" \
  "$src/examples/SimpleService/MyService.idl"

# rtctree imports its stubs from the package rtctree.rtc.
cp -r "$out/rtctree/rtctree" "$out/rtctree-rustorb/"
rustorb-idl -bpython -Wbpackage=rtctree.rtc -C "$out/rtctree-rustorb" \
  -I"$out/rtctree/idl" "$out"/rtctree/idl/*.idl

common="$out/rustorb:$out/stubs:$out/OpenRTM-aist-Python:$src:$src/utils"
echo "$common" > "$out/python-path"
echo "$out/rtctree-rustorb:$out/rtshell:$common" > "$out/rtshell-path"
