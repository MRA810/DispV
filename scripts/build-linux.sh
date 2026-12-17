#!/bin/bash
# Builds dist/dispv_*.deb on Ubuntu. First install:
#   sudo apt install g++ cmake ninja-build pkg-config qt6-base-dev libavcodec-dev \
#     libavutil-dev libswscale-dev libpipewire-0.3-dev
set -euo pipefail
cd "$(dirname "$0")/.."
T=${DISPV_TOOLCHAIN:-$HOME/.cache/dispv-toolchain}
ARGS=()
if [ ! -d /usr/include/x86_64-linux-gnu/qt6/QtCore ] && [ -f "$T/env.sh" ]; then # private copy of the packages
  . "$T/env.sh"
  ARGS+=("-DCMAKE_PREFIX_PATH=$T/sysroot/usr")
fi
cmake -S . -B build-linux -G Ninja -DCMAKE_BUILD_TYPE=Release "${ARGS[@]}" >/dev/null
cmake --build build-linux
cpack --config build-linux/CPackConfig.cmake -B dist >/dev/null
rm -rf dist/_CPack_Packages
ls -lh dist/*.deb
