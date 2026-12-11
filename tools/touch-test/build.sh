#!/bin/sh
# Build the beryl touch test natively.  Intended for the phone (arm64, Qt 6.8)
# or any arm64 Debian trixie rootfs with qt6-base-dev installed.
set -eu

HERE=$(cd "$(dirname "$0")" && pwd)
BUILD="${BUILD:-$HERE/build}"

cmake -S "$HERE" -B "$BUILD" -DCMAKE_BUILD_TYPE=Release
cmake --build "$BUILD" -j"$(nproc)"
echo "built: $BUILD/touch-test"
