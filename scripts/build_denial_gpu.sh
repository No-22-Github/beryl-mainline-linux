#!/bin/bash
# Build the compositor only. Keep the matching packaged Flutter engine and UI.
set -euo pipefail
repo=$(cd "$(dirname "$0")/.." && pwd)
out="$repo/prebuilt/hybris/denial"
mkdir -p "$out"
container=$(docker create --platform linux/arm64 \
    -v "$repo/drivers/denial:/patches:ro" \
    -v beryl-denial-cargo:/usr/local/cargo/registry \
    -v beryl-denial-target:/target \
    -e CARGO_TARGET_DIR=/target -e CARGO_NET_GIT_FETCH_WITH_CLI=true \
    "${IMAGE:-rust:1.98.0-trixie}" bash /patches/build.sh)
trap 'docker rm -f "$container" >/dev/null' EXIT
docker start -a "$container"
docker cp "$container:/out/." "$out/"
