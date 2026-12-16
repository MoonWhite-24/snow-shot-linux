#!/usr/bin/env bash
# Build a Debian package from an already-built Snow Shot Linux tree.
# Usage: linux-port/package-deb.sh [--build-dir DIR] [--version VER] [--out DIR]
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="$ROOT/build/linux-debug"
VERSION="$(cat "$ROOT/linux-port/VERSION")"
ARCH="$(dpkg --print-architecture)"
OUT_DIR="$ROOT/dist"

while [[ $# -gt 0 ]]; do
    case "$1" in
        --build-dir) BUILD_DIR="$2"; shift 2 ;;
        --version) VERSION="$2"; shift 2 ;;
        --out) OUT_DIR="$2"; shift 2 ;;
        -h|--help) sed -n '2,4p' "$0"; exit 0 ;;
        *) echo "unknown option: $1" >&2; exit 2 ;;
    esac
done

BIN_DIR="$BUILD_DIR/snow_shot"
BIN="$BIN_DIR/snow_shot"
[[ -x "$BIN" ]] || { echo "error: $BIN not found; build first" >&2; exit 1; }

NAME="snow-shot"
STAGE="$ROOT/build/package/${NAME}_${VERSION}_${ARCH}"
APPDIR="$STAGE/opt/snow-shot"
rm -rf "$STAGE"
install -d "$APPDIR" "$STAGE/DEBIAN" "$STAGE/usr/bin" \
    "$STAGE/usr/share/applications" \
    "$STAGE/usr/share/icons/hicolor/scalable/apps"

install -m755 "$BIN" "$APPDIR/snow_shot"
if [[ -x "$BIN_DIR/snow-ocr-process" ]]; then
    install -m755 "$BIN_DIR/snow-ocr-process" "$APPDIR/"
fi
# Companion shared libraries: the image-codec backend and the codec runtimes
# that this build resolves from /usr/local. The executable's RUNPATH contains
# $ORIGIN, so staging them next to the binary makes the package relocatable.
install -m755 "$BIN_DIR"/libsnow_shot_image_codec_backend.so "$APPDIR/"
# Lazily dlopen'ed media modules: recording/trim/webcam (FFmpeg) and QR (OpenCV).
# The loader looks in applicationDirPath first.
install -m755 "$BIN_DIR"/libsnow_shot_media.so "$APPDIR/"
install -m755 "$BIN_DIR"/libsnow_shot_qr.so "$APPDIR/"
install -m755 "$BIN_DIR"/libsnow_shot_recording.so "$APPDIR/"
for lib in /usr/local/lib/libjpeg.so.8* /usr/local/lib/libturbojpeg.so.0*; do
    [[ -e "$lib" ]] || continue
    install -m755 "$lib" "$APPDIR/"
done
if [[ -d "$BIN_DIR/assets" ]]; then
    cp -a "$BIN_DIR/assets" "$APPDIR/"
fi

# Strip debug symbols; the tree is built with the debug preset.
if command -v strip >/dev/null 2>&1; then
    strip --strip-unneeded "$APPDIR/snow_shot" "$APPDIR/libsnow_shot_image_codec_backend.so" \
        "$APPDIR/libsnow_shot_media.so" "$APPDIR/libsnow_shot_qr.so" \
        "$APPDIR/libsnow_shot_recording.so" || true
    for lib in "$APPDIR"/libjpeg.so.8* "$APPDIR"/libturbojpeg.so.0*; do
        [[ -e "$lib" ]] && strip --strip-unneeded "$lib" 2>/dev/null || true
    done
fi

sed "s|@EXEC@|/opt/snow-shot/snow_shot|g" \
    "$ROOT/linux-port/desktop/snow_shot.desktop" \
    > "$STAGE/usr/share/applications/snow-shot.desktop"
chmod 644 "$STAGE/usr/share/applications/snow-shot.desktop"

# Optional KWin binary plugin for global mouse gestures. It must match the
# distribution's KWin ABI, so it is only staged when built on this machine.
KWIN_PLUGIN="${KWIN_PLUGIN:-$ROOT/build/kwin-plugin/snowshot_gestures.so}"
if [[ -f "$KWIN_PLUGIN" ]]; then
    MULTIARCH="$(dpkg-architecture -qDEB_HOST_MULTIARCH 2>/dev/null || true)"
    if [[ -z "$MULTIARCH" ]]; then
        MULTIARCH="${ARCH}-linux-gnu"
    fi
    PLUGIN_DIR="$STAGE/usr/lib/$MULTIARCH/qt6/plugins/kwin/plugins"
    install -d "$PLUGIN_DIR"
    install -m644 "$KWIN_PLUGIN" "$PLUGIN_DIR/snowshot_gestures.so"
fi
install -m644 "$ROOT/snow_shot/resources/app-icon.svg" \
    "$STAGE/usr/share/icons/hicolor/scalable/apps/snow-shot.svg"
ln -s /opt/snow-shot/snow_shot "$STAGE/usr/bin/snow_shot"

# Derive runtime package dependencies from the executable's resolved system
# libraries. Libraries bundled next to the binary (and /usr/local fallbacks)
# have no package owner and are intentionally omitted.
mapfile -t DEP_PKGS < <(
    for binary in "$BIN" "$BIN_DIR/libsnow_shot_media.so" "$BIN_DIR/libsnow_shot_qr.so" \
        "$BIN_DIR/libsnow_shot_recording.so"; do
        ldd "$binary" 2>/dev/null
    done |
        awk '$3 ~ /^\// {print $3}' |
        while IFS= read -r lib; do
            resolved="$(realpath -m "$lib" 2>/dev/null || printf '%s' "$lib")"
            pkg="$(dpkg -S "$resolved" 2>/dev/null | head -n1 | cut -d: -f1 || true)"
            [[ -n "$pkg" ]] && printf '%s\n' "$pkg"
        done | sort -u
)
# Dlopen'ed X11 backends and PulseAudio capture tools are not visible to ldd.
DEPENDS="$(printf '%s\n' "${DEP_PKGS[@]}" libxtst6 libxext6 pulseaudio-utils |
    sort -u | paste -sd, -)"
INSTALLED_SIZE="$(du -sk "$STAGE" | cut -f1)"

cat > "$STAGE/DEBIAN/control" <<EOF
Package: $NAME
Version: $VERSION
Architecture: $ARCH
Maintainer: Snow Shot Linux Port <noreply@localhost>
Section: graphics
Priority: optional
Installed-Size: $INSTALLED_SIZE
Depends: $DEPENDS
Description: Screenshot capture, annotation and pinned windows
 Snow Shot is a screenshot tool with region and window capture, annotation,
 clipboard and file export, and pin-to-screen windows. This package is the
 Linux port built from the upstream Snow Shot sources with KDE, X11 and
 portal backends.
EOF
chmod 644 "$STAGE/DEBIAN/control"

cat > "$STAGE/DEBIAN/postinst" <<'EOS'
#!/bin/sh
set -e
# KWin authorises ScreenShot2 through this desktop entry but resolves it via
# KDE's service cache. Refresh that cache for the desktop user so screen
# recording works immediately instead of requiring a logout/login.
if command -v kbuildsycoca6 >/dev/null 2>&1; then
    target_user="${SUDO_USER:-}"
    if [ -z "$target_user" ] && [ -n "${PKEXEC_UID:-}" ]; then
        target_user="$(getent passwd "$PKEXEC_UID" | cut -d: -f1)"
    fi
    if [ -n "$target_user" ] && [ "$target_user" != "root" ] &&
        command -v runuser >/dev/null 2>&1; then
        runuser -u "$target_user" -- kbuildsycoca6 --noincremental >/dev/null 2>&1 || true
    fi
fi
exit 0
EOS
chmod 755 "$STAGE/DEBIAN/postinst"

mkdir -p "$OUT_DIR"
DEB="$OUT_DIR/${NAME}_${VERSION}_${ARCH}.deb"
dpkg-deb --root-owner-group -Zxz --build "$STAGE" "$DEB" >/dev/null
echo "Built $DEB"
echo "Depends: $DEPENDS"
