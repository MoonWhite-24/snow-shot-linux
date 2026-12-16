#!/usr/bin/env bash
# Snow Shot Linux port — reproducible build script (KDE Plasma / Wayland target)
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-$ROOT/build/linux-debug}"
SHIMS="$ROOT/linux-port/cmake"
PORT_VERSION="$(cat "$ROOT/linux-port/VERSION")"

export PATH="$HOME/.cargo/bin:$PATH"

cmake -S "$ROOT" -B "$BUILD_DIR" -G Ninja \
  -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_CXX_SCAN_FOR_MODULES=OFF \
  -DCMAKE_PREFIX_PATH="$SHIMS/lcms2;$SHIMS/Qt6GuiPrivate;$SHIMS/minizip-ng" \
  -DSNOW_APPS_BUILD_TESTS=OFF \
  -DSNOW_APPS_BUILD_BENCHMARKS=OFF \
  -DSNOW_APPS_BUILD_SNOW_SHOT_MINI=OFF \
  -DSNOW_APPS_STRICT_COMPILE=OFF \
  -DSNOW_SHOT_LINUX_SYSTEM_ZLIB=ON \
  -DSNOW_SHOT_LINUX_QT_SHIM=ON \
  -DSNOW_SHOT_LINUX_DISABLE_UPDATER=ON \
  -DSNOW_SHOT_LINUX_PORT_VERSION="$PORT_VERSION" \
  -DSNOW_FFMPEG_ROOT=/usr \
  "$@"
cmake --build "$BUILD_DIR" --target snow_shot -j "${JOBS:-4}"
echo "Built: $BUILD_DIR/snow_shot/snow_shot"

# Optional KWin binary plugin: global mouse gestures on KDE Wayland. Building it
# requires the KWin development package; the application still runs without it.
KWIN_PLUGIN_BUILD="${KWIN_PLUGIN_BUILD:-$ROOT/build/kwin-plugin}"
if compgen -G "/usr/lib/*/cmake/KWin/KWinConfig.cmake" >/dev/null ||
   compgen -G "/usr/lib/cmake/KWin/KWinConfig.cmake" >/dev/null ||
   compgen -G "/usr/lib64/cmake/KWin/KWinConfig.cmake" >/dev/null; then
    echo "Building KWin gestures plugin"
    cmake -S "$ROOT/linux-port/kwin-plugin" -B "$KWIN_PLUGIN_BUILD" -G Ninja \
        -DCMAKE_BUILD_TYPE=RelWithDebInfo
    cmake --build "$KWIN_PLUGIN_BUILD" -j "${JOBS:-4}"
    echo "Built: $KWIN_PLUGIN_BUILD/snowshot_gestures.so"
else
    echo "KWin development package not found; skipping the gestures plugin"
fi
