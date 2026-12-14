#!/usr/bin/env bash
# Install the already-built Snow Shot binary into the user's home.
# Usage:
#   linux-port/install-linux.sh [--build-dir DIR] [--prefix DIR]
# Defaults: build dir build/linux-debug, prefix ~/.local
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="$ROOT/build/linux-debug"
PREFIX="${PREFIX:-$HOME/.local}"

while [[ $# -gt 0 ]]; do
    case "$1" in
        --build-dir) BUILD_DIR="$2"; shift 2 ;;
        --prefix) PREFIX="$2"; shift 2 ;;
        -h|--help) sed -n '2,8p' "$0"; exit 0 ;;
        *) echo "unknown option: $1" >&2; exit 2 ;;
    esac
done

BIN="$BUILD_DIR/snow_shot/snow_shot"
if [[ ! -x "$BIN" ]]; then
    echo "error: $BIN not found; build first (cmake --build $BUILD_DIR --target snow_shot)" >&2
    exit 1
fi

install -d "$PREFIX/bin" "$PREFIX/share/applications" \
    "$PREFIX/share/icons/hicolor/scalable/apps"
install -m755 "$BIN" "$PREFIX/bin/snow_shot"
if [[ -x "$BUILD_DIR/snow_shot/snow-ocr-process" ]]; then
    install -m755 "$BUILD_DIR/snow_shot/snow-ocr-process" "$PREFIX/bin/"
fi
# The executable's RUNPATH is $ORIGIN; its image-codec backend and any locally
# built codec runtimes must travel with it.
for lib in "$BUILD_DIR/snow_shot"/*.so*; do
    [[ -e "$lib" ]] || continue
    install -m755 "$lib" "$PREFIX/bin/"
done
for lib in /usr/local/lib/libjpeg.so.8* /usr/local/lib/libturbojpeg.so.0*; do
    [[ -e "$lib" ]] || continue
    install -m755 "$lib" "$PREFIX/bin/"
done
sed "s|@EXEC@|$PREFIX/bin/snow_shot|g" "$ROOT/linux-port/desktop/snow_shot.desktop" \
    > "$PREFIX/share/applications/snow_shot.desktop"
chmod 644 "$PREFIX/share/applications/snow_shot.desktop"
install -m644 "$ROOT/snow_shot/resources/app-icon.svg" \
    "$PREFIX/share/icons/hicolor/scalable/apps/snow_shot.svg"

# QR-recognition models are staged next to the build binary and loaded relative
# to applicationDirPath; keep that layout in the install prefix.
if [[ -d "$BUILD_DIR/snow_shot/assets" ]]; then
    cp -a "$BUILD_DIR/snow_shot/assets" "$PREFIX/bin/"
fi

# Refresh the desktop/icon caches when the tools are available.
command -v update-desktop-database >/dev/null 2>&1 && \
    update-desktop-database "$PREFIX/share/applications" >/dev/null 2>&1 || true
command -v gtk-update-icon-cache >/dev/null 2>&1 && \
    gtk-update-icon-cache -f -t "$PREFIX/share/icons/hicolor" >/dev/null 2>&1 || true
# KWin authorises ScreenShot2 through the desktop entry, but reads KDE's service
# cache. Rebuild it so recording works without logging out and back in.
command -v kbuildsycoca6 >/dev/null 2>&1 && \
    kbuildsycoca6 --noincremental >/dev/null 2>&1 || true

cat <<MSG
Installed:
  $PREFIX/bin/snow_shot
  $PREFIX/share/applications/snow_shot.desktop
  $PREFIX/share/icons/hicolor/scalable/apps/snow_shot.svg

Launch from the application menu ("Snow Shot") or run: $PREFIX/bin/snow_shot
MSG
