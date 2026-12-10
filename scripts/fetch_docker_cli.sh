#!/bin/bash
# Debian 13's docker.io no longer ships the `docker` CLI (it is only a
# Recommends: docker-cli, which has no candidate in trixie).  Fetch the
# official static CLI for arm64 and cache it in prebuilt/docker-cli/docker.
#
# Usage: scripts/fetch_docker_cli.sh [version]
set -euo pipefail

REPO=$(cd "$(dirname "$0")/.." && pwd)
VER=${1:-27.5.1}
OUT="$REPO/prebuilt/docker-cli"
TGZ=/tmp/docker-cli-$VER.tgz

mkdir -p "$OUT"

if [ -x "$OUT/docker" ]; then
    echo "already present: $OUT/docker"
    exit 0
fi

URLS=(
    "https://mirrors.aliyun.com/docker-ce/linux/static/stable/aarch64/docker-$VER.tgz"
    "https://mirrors.tuna.tsinghua.edu.cn/docker-ce/linux/static/stable/aarch64/docker-$VER.tgz"
    "https://download.docker.com/linux/static/stable/aarch64/docker-$VER.tgz"
)

for url in "${URLS[@]}"; do
    echo "== trying $url"
    if curl -fL --connect-timeout 10 --max-time 600 -o "$TGZ" "$url"; then
        break
    fi
done

[ -s "$TGZ" ] || { echo "download failed" >&2; exit 1; }

rm -rf /tmp/docker-cli-extract
mkdir -p /tmp/docker-cli-extract
tar xzf "$TGZ" -C /tmp/docker-cli-extract
install -m755 /tmp/docker-cli-extract/docker/docker "$OUT/docker"
rm -rf /tmp/docker-cli-extract "$TGZ"
ls -lh "$OUT/docker"
