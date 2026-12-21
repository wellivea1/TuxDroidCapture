#!/usr/bin/env bash
set -euo pipefail

# Build scrcpy-server-tdc DEX + SHA256 manifest on GNU/Linux.
# Build-time only (JDK 17/21 + Android SDK platform & build-tools).
# End-user / distro builds consume the prebuilt verified DEX + manifest.

UPSTREAM="${1:?Usage: build-camera-server.sh <scrcpy-src> <version> <android-platform-dir> <build-tools-dir> <out-dir>}"
VERSION="${2:?Missing scrcpy version}"
PLATFORM="${3:?Missing Android platform dir containing android.jar and framework.aidl}"
BUILD_TOOLS="${4:?Missing Android build-tools dir containing aidl and lib/d8.jar}"
OUT_DIR="${5:?Missing output directory}"

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
WORK_DIR="$OUT_DIR/work"
mkdir -p "$WORK_DIR/classes" "$WORK_DIR/dex"

for req in "$PLATFORM/android.jar" "$PLATFORM/framework.aidl" "$BUILD_TOOLS/aidl" "$BUILD_TOOLS/lib/d8.jar"; do
    [[ -f "$req" ]] || { echo "Missing required Android SDK artifact: $req" >&2; exit 1; }
done
command -v javac >/dev/null || { echo "Missing javac in PATH" >&2; exit 1; }
command -v jar >/dev/null || { echo "Missing jar in PATH" >&2; exit 1; }
command -v java >/dev/null || { echo "Missing java in PATH" >&2; exit 1; }

python3 "$SCRIPT_DIR/prepare-camera-server.py" \
    --upstream "$UPSTREAM" \
    --version "$VERSION" \
    --out "$WORK_DIR"

while IFS= read -r -d '' aidl_file; do
    "$BUILD_TOOLS/aidl" \
        "-p$PLATFORM/framework.aidl" \
        "-I$WORK_DIR/sources/aidl" \
        "-o$WORK_DIR/generated" \
        "$aidl_file"
done < <(find "$WORK_DIR/sources/aidl" -type f -name '*.aidl' -print0)

find "$WORK_DIR/sources/java" "$WORK_DIR/generated" -type f -name '*.java' | sort > "$WORK_DIR/java-sources.txt"

javac -encoding UTF-8 -source 17 -target 17 \
    -classpath "$PLATFORM/android.jar" \
    -d "$WORK_DIR/classes" \
    "@$WORK_DIR/java-sources.txt"

jar --create --file "$WORK_DIR/server-classes.jar" -C "$WORK_DIR/classes" .

java -cp "$BUILD_TOOLS/lib/d8.jar" com.android.tools.r8.D8 \
    --release --min-api 21 \
    --lib "$PLATFORM/android.jar" \
    --output "$WORK_DIR/dex" \
    "$WORK_DIR/server-classes.jar"

SERVER_OUT="$OUT_DIR/scrcpy-server-tdc"
jar --create --file "$SERVER_OUT" -C "$WORK_DIR/dex" classes.dex

python3 - "$WORK_DIR/server-source-manifest.json" "$SERVER_OUT" "$OUT_DIR/tdc-camera-server.json" <<'PY'
import hashlib, json, subprocess, sys
from pathlib import Path
manifest = json.loads(Path(sys.argv[1]).read_text(encoding="utf-8"))
server_path = Path(sys.argv[2])
manifest["sha256"] = hashlib.sha256(server_path.read_bytes()).hexdigest()
ver = subprocess.run(["java", "-version"], capture_output=True, text=True, check=False)
manifest["java"] = (ver.stderr or ver.stdout).strip().replace("\n", " ")
Path(sys.argv[3]).write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
PY

echo "Built scrcpy-server-tdc: $SERVER_OUT"
