#!/bin/bash
# Builds dist/DispV-<version>-windows-x64.zip on Linux. Needs a MinGW-w64 compiler, Qt for
# Windows (MinGW), matching Qt host tools and a shared FFmpeg 8.1 build.
set -euo pipefail
cd "$(dirname "$0")/.."
T=${DISPV_TOOLCHAIN:-$HOME/.cache/dispv-toolchain}
QT=$T/win/qt/6.10.2/mingw_64
FF=$(ls -d "$T"/win/ffx/*/ | head -1)
R=
if [ -d "$T/sysroot" ]; then # private copy of the Linux packages
  R=$T/sysroot
  export PATH=$T/venv/bin:$PATH LD_LIBRARY_PATH=$R/usr/lib/x86_64-linux-gnu
fi
CROSS=$R/usr/bin/x86_64-w64-mingw32
VERSION=$(sed -n 's/^project(DispV VERSION \([0-9.]*\).*/\1/p' CMakeLists.txt)
ZIP=DispV-$VERSION-windows-x64.zip
export PKG_CONFIG_LIBDIR=$FF/lib/pkgconfig
unset PKG_CONFIG_PATH PKG_CONFIG_SYSROOT_DIR

cmake -S . -B build-windows -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE="$PWD/cmake/mingw-w64.cmake" -DMINGW_PREFIX="$CROSS" \
  -DCMAKE_PREFIX_PATH="$QT" -DQT_HOST_PATH="$R/usr" \
  -DQT_HOST_PATH_CMAKE_DIR="$R/usr/lib/x86_64-linux-gnu/cmake" -DPKG_CONFIG_ARGN=--define-prefix >/dev/null
cmake --build build-windows

OUT=dist/DispV
rm -rf "$OUT"
mkdir -p "$OUT"/{platforms,styles,licenses}
cp build-windows/dispv.exe "$OUT/DispV.exe"
cp "$QT"/bin/Qt6{Core,Gui,Widgets,Network,OpenGL,OpenGLWidgets}.dll "$OUT/"
cp "$QT/plugins/platforms/qwindows.dll" "$OUT/platforms/"
cp "$QT"/plugins/styles/*.dll "$OUT/styles/" 2>/dev/null || true
cp "$FF"/bin/{avcodec-62,avutil-60,swscale-9,swresample-6}.dll "$OUT/"
cp LICENSE THIRD-PARTY.md "$OUT/"
cp "$FF/LICENSE.txt" "$OUT/licenses/FFmpeg.txt"
cp third_party/monocypher/LICENCE.md "$OUT/licenses/Monocypher.md"
cp packaging/licenses/* "$OUT/licenses/"
cp -r packaging/windows/driver "$OUT/driver"
for dll in libstdc++-6.dll libgcc_s_seh-1.dll libwinpthread-1.dll; do
  cp "$(find "$R/usr/lib/gcc/x86_64-w64-mingw32" "$R/usr/x86_64-w64-mingw32" -name "$dll" | grep -v win32 | head -1)" "$OUT/"
done
"$CROSS-strip" "$OUT/DispV.exe"
(cd dist && rm -f "$ZIP" && python3 -m zipfile -c "$ZIP" DispV)
ls -lh "dist/$ZIP"
