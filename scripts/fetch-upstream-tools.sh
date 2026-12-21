#!/usr/bin/env bash
set -euo pipefail

# Reproducibly fetch pinned upstream scrcpy v5.1 source and minimal Android API 37
# build artifacts (android.jar, framework.aidl, aidl, d8.jar) into tools/ (gitignored)
# and build both scrcpy-server-tdc and scrcpy-tdc.

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
TOOLS_DIR="$REPO_ROOT/tools"

SCRCPY_VERSION="5.1"
PLAT_ZIP="platform-37.0_r02.zip"
PLAT_SHA1="ed8ebf7f8822a4de5686d427f237d2fa30ff7410"
BT_ZIP="build-tools_r36_linux.zip"
BT_SHA1="b0b6376977657e8ad9b969bacf4093601da2c6fb"

mkdir -p "$TOOLS_DIR/android-sdk"

if [[ ! -d "$TOOLS_DIR/scrcpy-$SCRCPY_VERSION" ]]; then
    curl -fsSL "https://github.com/Genymobile/scrcpy/archive/refs/tags/v$SCRCPY_VERSION.tar.gz" \
        -o "$TOOLS_DIR/scrcpy-$SCRCPY_VERSION.tar.gz"
    tar -xzf "$TOOLS_DIR/scrcpy-$SCRCPY_VERSION.tar.gz" -C "$TOOLS_DIR"
fi

if [[ ! -f "$TOOLS_DIR/android-sdk/platform/android-37.0/android.jar" ]]; then
    curl -fsSL "https://dl.google.com/android/repository/$PLAT_ZIP" -o "$TOOLS_DIR/$PLAT_ZIP"
    echo "$PLAT_SHA1  $TOOLS_DIR/$PLAT_ZIP" | sha1sum -c -
    unzip -q -o "$TOOLS_DIR/$PLAT_ZIP" 'android-*/android.jar' 'android-*/framework.aidl' \
        -d "$TOOLS_DIR/android-sdk/platform"
fi

if [[ ! -f "$TOOLS_DIR/android-sdk/build-tools/android-16/lib/d8.jar" ]]; then
    curl -fsSL "https://dl.google.com/android/repository/$BT_ZIP" -o "$TOOLS_DIR/$BT_ZIP"
    echo "$BT_SHA1  $TOOLS_DIR/$BT_ZIP" | sha1sum -c -
    unzip -q -o "$TOOLS_DIR/$BT_ZIP" 'android-*/aidl' 'android-*/lib/d8.jar' 'android-*/lib64/*' \
        -d "$TOOLS_DIR/android-sdk/build-tools"
fi

"$REPO_ROOT/android-server/build-camera-server.sh" \
    "$TOOLS_DIR/scrcpy-$SCRCPY_VERSION" \
    "$SCRCPY_VERSION" \
    "$TOOLS_DIR/android-sdk/platform/android-37.0" \
    "$TOOLS_DIR/android-sdk/build-tools/android-16" \
    "$REPO_ROOT/build/android-server"

"$REPO_ROOT/scripts/build-scrcpy-tdc.sh" \
    "$TOOLS_DIR/scrcpy-$SCRCPY_VERSION" \
    "$REPO_ROOT/build/scrcpy-tdc" \
    "$REPO_ROOT/build/android-server/scrcpy-server-tdc"

echo "Done: scrcpy-tdc and scrcpy-server-tdc are ready in build/scrcpy-tdc/"
