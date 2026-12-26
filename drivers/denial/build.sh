#!/bin/bash
set -euo pipefail
export DEBIAN_FRONTEND=noninteractive
apt-get update -qq
apt-get install -y -qq --no-install-recommends git cmake pkg-config glslc spirv-tools \
    libwayland-dev wayland-protocols libgbm-dev libseat-dev libinput-dev libudev-dev \
    libxkbcommon-dev libpam0g-dev libpipewire-0.3-dev libdbus-1-dev libdisplay-info-dev \
    libei-dev libpulse-dev liblcms2-dev libsystemd-dev libclang-dev libvulkan-dev \
    libdrm-dev libegl-dev >/dev/null
checkout() {
    git init -q "$1"
    git -C "$1" fetch -q --depth 1 "$2" "$3"
    git -C "$1" checkout -q --detach "$3"
    git -C "$1" apply "/patches/$4"
}
checkout /denial https://github.com/denialwm/denial.git \
    b6e73218cd08fccec245b500f27d2e156e3f0633 stagecraft-pvr.patch
checkout /wsi https://github.com/Sky1-Linux/vulkan-wsi-layer.git \
    ce919e2907472ea9c3625e17d6dc3ea69c001f22 wayland-pvr.patch
cd /denial/compositor/stagecraft/src/shaders
for shader in compose.vert compose.frag; do
    glslc -O --target-env=vulkan1.3 "$shader" -o "$shader.spv"
    spirv-val --target-env vulkan1.3 "$shader.spv"
done
cd /denial/compositor
export CARGO_PROFILE_RELEASE_LTO=false CARGO_PROFILE_RELEASE_CODEGEN_UNITS=16
export CARGO_PROFILE_RELEASE_OPT_LEVEL=2
cargo build --locked --release --features flutter --bin deniald
cmake -S /wsi -B /wbuild -DCMAKE_BUILD_TYPE=Release -DBUILD_WSI_X11=OFF \
    -DBUILD_WSI_WAYLAND=ON -DCMAKE_C_FLAGS=-I/usr/include/libdrm
cmake --build /wbuild -j"$(nproc)"
mkdir -p /out
install -m755 "$CARGO_TARGET_DIR/release/deniald" /out/
install -m755 /wbuild/libVkLayer_window_system_integration.so /out/
sed '/"disable_environment"/i\        "enable_environment": { "DENIAL_STAGECRAFT_RENDER_NODE": "/dev/dri/renderD128" },' \
    /wbuild/VkLayer_window_system_integration.json >/out/beryl-wsi.json
install -m644 /wsi/LICENSE /out/WSI-LICENSE
install -m644 /denial/LICENSE /out/Denial-LICENSE
