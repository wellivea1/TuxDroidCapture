#!/usr/bin/env python3
"""Prepare the bounded, audited TuxDroid Capture physical-camera scrcpy server extension.

Leaves upstream tools/scrcpy-<version> untouched and emits a derived server
source tree + SHA256 source manifest. Fails immediately if any upstream anchor
differs. Derived from WinDroidCapture's prepare-camera-server.py (Apache-2.0).
"""
from pathlib import Path
import argparse
import hashlib
import json
import shutil


def replace_once(text: str, old: str, new: str, label: str) -> str:
    count = text.count(old)
    if count != 1:
        raise SystemExit(f"Upstream camera patch anchor mismatch ({count} hits) for: {label}")
    return text.replace(old, new, 1)


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--upstream", required=True, help="Path to pinned upstream scrcpy source root")
    parser.add_argument("--version", required=True, help="Pinned upstream scrcpy version string (e.g. 5.0.1)")
    parser.add_argument("--out", required=True, help="Output build directory for derived server sources")
    args = parser.parse_args()

    here = Path(__file__).resolve().parent
    source = Path(args.upstream).resolve() / "server/src/main"
    if not source.is_dir():
        raise SystemExit(f"Missing upstream server source tree: {source}")

    out = Path(args.out).resolve()
    target = out / "sources"
    if target.exists():
        shutil.rmtree(target)
    target.mkdir(parents=True, exist_ok=True)
    for path in source.rglob("*"):
        if path.is_file():
            dest = target / path.relative_to(source)
            dest.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(path, dest)

    camera = target / "java/com/genymobile/scrcpy/video/CameraCapture.java"
    text = camera.read_text(encoding="utf-8")
    text = replace_once(
        text,
        "    private String cameraId;",
        "    private String cameraId;\n    private String physicalCameraId;\n    private boolean physicalResultReported;",
        "cameraId field",
    )
    text = replace_once(
        text,
        "            cameraId = selectCamera(explicitCameraId, cameraFacing);",
        "            String[] identity = TdcPhysicalCameras.resolve(explicitCameraId);\n"
        "            cameraId = selectCamera(identity[0], cameraFacing);\n"
        "            physicalCameraId = identity[1];\n"
        "            TdcPhysicalCameras.validate(cameraId, physicalCameraId, highSpeed, zoom);",
        "selectCamera",
    )
    text = replace_once(
        text,
        '            Ln.i("Using camera \'" + cameraId + "\'");',
        '            Ln.i("Using camera \'" + cameraId + "\'");\n'
        "            if (physicalCameraId != null) {\n"
        '                Ln.i("TDC physical output bound: logical=" + cameraId + " physical=" + physicalCameraId);\n'
        "            }",
        "using camera log",
    )
    text = replace_once(
        text,
        "captureSize = selectSize(cameraId, explicitSize, maxSize, aspectRatio, highSpeed);",
        "captureSize = selectSize(physicalCameraId == null ? cameraId : physicalCameraId, explicitSize, maxSize, aspectRatio, highSpeed);",
        "selectSize",
    )
    text = replace_once(
        text,
        "        OutputConfiguration outputConfig = new OutputConfiguration(captureSurface);",
        "        OutputConfiguration outputConfig = new OutputConfiguration(captureSurface);\n"
        "        if (physicalCameraId != null) {\n"
        "            outputConfig.setPhysicalCameraId(physicalCameraId);\n"
        "        }",
        "OutputConfiguration",
    )
    text = replace_once(
        text,
        "requestBuilder = cameraDevice.createCaptureRequest(CameraDevice.TEMPLATE_RECORD);",
        "requestBuilder = physicalCameraId == null ? cameraDevice.createCaptureRequest(CameraDevice.TEMPLATE_RECORD)\n"
        "                            : cameraDevice.createCaptureRequest(CameraDevice.TEMPLATE_RECORD, Collections.singleton(physicalCameraId));",
        "createCaptureRequest",
    )
    anchor = "        CameraCaptureSession.CaptureCallback callback = new CameraCaptureSession.CaptureCallback() {"
    text = replace_once(
        text,
        anchor,
        anchor + "\n"
        "            @Override\n"
        "            public void onCaptureCompleted(CameraCaptureSession session, CaptureRequest request, android.hardware.camera2.TotalCaptureResult result) {\n"
        "                if (physicalCameraId != null && !physicalResultReported) {\n"
        "                    android.hardware.camera2.CaptureResult member = result.getPhysicalCameraResults().get(physicalCameraId);\n"
        "                    if (member != null) {\n"
        "                        physicalResultReported = true;\n"
        '                        Ln.i("TDC physical result confirmed: physical=" + physicalCameraId\n'
        '                                + " focal-mm=" + member.get(android.hardware.camera2.CaptureResult.LENS_FOCAL_LENGTH));\n'
        "                    }\n"
        "                }\n"
        "            }",
        "CaptureCallback",
    )
    camera.write_text(text, encoding="utf-8", newline="\n")

    log = target / "java/com/genymobile/scrcpy/util/LogUtils.java"
    text = log.read_text(encoding="utf-8")
    start = text.index("    public static String buildCameraListMessage(")
    end = text.index("    private static String getFormattedUniqueSet(", start)
    fragment = text[start:end]
    fragment = replace_once(
        fragment,
        'new StringBuilder("List of cameras:")',
        'new StringBuilder("List of cameras: [TDC camera API 1]")',
        "List of cameras header",
    )
    fragment = replace_once(
        fragment,
        "                    builder.append(')');",
        "                    com.genymobile.scrcpy.video.TdcPhysicalCameras.appendMetadata(builder, characteristics);\n"
        "                    builder.append(')');",
        "appendMetadata",
    )
    fragment = replace_once(
        fragment,
        "                    }\n                }\n            }\n        } catch (CameraAccessException e)",
        "                    }\n"
        "                    com.genymobile.scrcpy.video.TdcPhysicalCameras.append(builder, id, includeSizes);\n"
        "                }\n            }\n        } catch (CameraAccessException e)",
        "append physical cameras",
    )
    log.write_text(text[:start] + fragment + text[end:], encoding="utf-8", newline="\n")

    shutil.copy2(here / "TdcPhysicalCameras.java", target / "java/com/genymobile/scrcpy/video/TdcPhysicalCameras.java")
    generated = out / "generated/com/genymobile/scrcpy"
    generated.mkdir(parents=True, exist_ok=True)
    (generated / "BuildConfig.java").write_text(
        f'package com.genymobile.scrcpy; public final class BuildConfig {{ public static final boolean DEBUG=false; public static final String VERSION_NAME="{args.version}"; }}\n',
        encoding="utf-8",
    )

    manifest = {
        "upstream": f"scrcpy {args.version}",
        "tdc_camera_api": 1,
        "mechanism": "OutputConfiguration.setPhysicalCameraId; existing camera_id argument, no wire change",
        "modified_files": ["CameraCapture.java", "LogUtils.java"],
        "extension": "TdcPhysicalCameras.java",
        "upstream_source_hashes": {},
    }
    for rel in ("java/com/genymobile/scrcpy/video/CameraCapture.java", "java/com/genymobile/scrcpy/util/LogUtils.java"):
        manifest["upstream_source_hashes"][rel] = hashlib.sha256((source / rel).read_bytes()).hexdigest()
    (out / "server-source-manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    print(f"Prepared isolated upstream server extension (TDC camera API 1) in {out}")


if __name__ == "__main__":
    main()
