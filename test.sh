#!/usr/bin/env bash
# Builds the SDK for this computer and runs its tests, with a pretend device and with the
# sample blind over real TLS. Needs CMake 3.25, Ninja, a C++20 compiler, Python 3.10 with venv,
# and OpenSSL 3.
set -euo pipefail
cd "$(dirname "$0")"
build="$PWD/build"

echo "== The core uses no chip, OS or TLS header"
python3 test/check_headers.py fwlaunch

echo "== Build"
cmake -S . -B "$build" -G Ninja >"$build.log" 2>&1 || { cat "$build.log"; exit 1; }
cmake --build "$build" >"$build.log" 2>&1 || { tail -50 "$build.log"; exit 1; }

echo "== Core, with a pretend device"
"$build/test/core_test" >"$build.log" 2>&1 || { cat "$build.log"; exit 1; }
tail -1 "$build.log"

echo "== A pretend blind, with real TLS and signatures"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
pigweed="$build/_deps/pigweed-src"
"$build/fwlaunch_tools/bin/protoc" -Iproto -Itest/dusk/generated \
  -I"$pigweed/pw_rpc" --python_out="$work" device/v1/device.proto fwlaunch/options.proto \
  dusk.proto "$pigweed/pw_rpc/internal/packet.proto"
mkdir -p "$work/pw_rpc" && mv "$work/internal" "$work/pw_rpc/"
PYTHONPATH="$pigweed/pw_tokenizer/py" "$build/fwlaunch_tools/bin/python3" test/device_test.py \
  --device "$build/test/dusk/dusk_device" \
  --tokens "$build/test/dusk/dusk_device.tokens.csv" --work "$work"
rm -f "$build.log"

