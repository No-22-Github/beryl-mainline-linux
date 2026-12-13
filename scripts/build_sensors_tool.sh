#!/bin/bash
# Build the beryl-sensors real-time Bubble Level / Compass / Sensor HUD tool
# natively for arm64 inside Docker -> prebuilt/tools-arm64/beryl-sensors.
#
# Usage: scripts/build_sensors_tool.sh
set -euo pipefail

REPO=$(cd "$(dirname "$0")/.." && pwd)
IMAGE=${IMAGE:-mt6855-kbuild:bookworm}
OUT="$REPO/prebuilt/tools-arm64"

mkdir -p "$OUT"

if ! docker image inspect "$IMAGE" >/dev/null 2>&1; then
    docker build -t "$IMAGE" -f "$REPO/docker/Dockerfile.kbuild" "$REPO/docker"
fi

echo "== building beryl-sensors (arm64) =="
CID=$(docker create --platform linux/arm64 \
    -v "$REPO/tools/beryl-sensors":/src:ro \
    "$IMAGE" bash -c '
set -euo pipefail
gcc -O2 -Wall -Wextra -Werror -o /tmp/beryl-sensors /src/beryl-sensors.c -lm
strip /tmp/beryl-sensors
ls -lh /tmp/beryl-sensors
')
trap 'docker rm -f "$CID" >/dev/null 2>&1 || true' EXIT

docker start -a "$CID"
docker cp "$CID":/tmp/beryl-sensors "$OUT/beryl-sensors"
docker rm -f "$CID" >/dev/null 2>&1 || true
trap - EXIT

chmod 755 "$OUT/beryl-sensors"
ls -lh "$OUT/beryl-sensors"
