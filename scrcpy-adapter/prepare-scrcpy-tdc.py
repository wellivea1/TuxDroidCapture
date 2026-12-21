#!/usr/bin/env python3
"""Prepare a patched Linux scrcpy-tdc client source tree from pinned upstream scrcpy.

Applies minimal, auditable patches:
  1. Session-owned remote server path (/data/local/tmp/tdc-scrcpy-%08x.jar) in app/src/server.c
     so TuxDroid Capture never overwrites stock scrcpy's server JAR.
  2. Replaces app/src/recorder.c with scrcpy-adapter/recorder_tdc.c (Export Protocol v4
     over inherited AF_UNIX SOCK_STREAM fd, zero file writing, zero speaker audio).
  3. Adds `--export-fd=<N>` CLI flag mapping cleanly to `tdc-fd:<N>` in cli.c / options.h.
"""
import argparse
from pathlib import Path
import shutil
import sys


def patch_exact(path: Path, replacements: dict[str, str], label: str) -> None:
    text = path.read_text(encoding="utf-8")
    for old, new in replacements.items():
        if new in text:
            continue
        count = text.count(old)
        if count != 1:
            raise SystemExit(
                f"ERROR: {label} anchor in {path} matched {count} times (expected 1):\n{old}"
            )
        text = text.replace(old, new, 1)
    path.write_text(text, encoding="utf-8", newline="\n")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--upstream", required=True, type=Path, help="Path to upstream scrcpy source tree")
    parser.add_argument("--out", required=True, type=Path, help="Output directory for patched scrcpy-tdc tree")
    args = parser.parse_args()

    repo_root = Path(__file__).resolve().parent.parent
    upstream = args.upstream.resolve()
    out = args.out.resolve()

    if not (upstream / "app" / "src" / "server.c").is_file():
        raise SystemExit(f"Not a valid upstream scrcpy source tree: {upstream}")

    if out.exists():
        shutil.rmtree(out)
    shutil.copytree(upstream, out)

    # 1. Copy Export Protocol v4 adapter & protocol serializer
    shutil.copy2(repo_root / "scrcpy-adapter" / "recorder_tdc.c", out / "app" / "src" / "recorder.c")
    tdc_inc = out / "app" / "src" / "tdc"
    tdc_inc.mkdir(parents=True, exist_ok=True)
    shutil.copy2(repo_root / "include" / "tdc" / "protocol.h", tdc_inc / "protocol.h")
    shutil.copy2(repo_root / "src" / "media" / "protocol.c", out / "app" / "src" / "tdc_protocol.c")

    # 2. Session-owned remote server JAR path
    patch_exact(
        out / "app" / "src" / "server.c",
        {
            '#define SC_DEVICE_SERVER_PATH "/data/local/tmp/scrcpy-server.jar"':
                '#define SC_DEVICE_SERVER_PATH "/data/local/tmp/tdc-scrcpy-%08x.jar"',
            "push_server(struct sc_intr *intr, const char *serial) {":
                "push_server(struct sc_intr *intr, const char *serial, uint32_t scid) {",
            "    bool ok = sc_adb_push(intr, serial, server_path, SC_DEVICE_SERVER_PATH, 0);":
                '    char remote[100];\n'
                '    snprintf(remote, sizeof(remote), SC_DEVICE_SERVER_PATH, (unsigned) scid);\n'
                '    bool ok = sc_adb_push(intr, serial, server_path, remote, 0);',
            '    cmd[count++] = "CLASSPATH=" SC_DEVICE_SERVER_PATH;':
                '    char classpath[128];\n'
                '    snprintf(classpath, sizeof(classpath), "CLASSPATH=" SC_DEVICE_SERVER_PATH, (unsigned) params->scid);\n'
                '    cmd[count++] = classpath;',
            "    ok = push_server(&server->intr, serial);":
                "    ok = push_server(&server->intr, serial, params->scid);",
        },
        "server.c session path",
    )

    # 3. Add tdc_protocol.c into app/meson.build
    patch_exact(
        out / "app" / "meson.build",
        {
            "'src/recorder.c',": "'src/recorder.c',\n    'src/tdc_protocol.c',",
        },
        "app/meson.build",
    )

    # 4. Wire --export-fd=<N> in scrcpy 5.1 cli.c -> record_filename = "tdc-fd:<N>"
    patch_exact(
        out / "app" / "src" / "cli.c",
        {
            "    OPT_RECORD_FORMAT,":
                "    OPT_EXPORT_FD,\n"
                "    OPT_RECORD_FORMAT,",
            '    {\n'
            '        .longopt_id = OPT_RECORD_FORMAT,\n'
            '        .longopt = "record-format",':
                '    {\n'
                '        .longopt_id = OPT_EXPORT_FD,\n'
                '        .longopt = "export-fd",\n'
                '        .argdesc = "fd",\n'
                '        .text = "Export raw media packets over inherited AF_UNIX socket fd (TuxDroid Capture protocol v4).",\n'
                '    },\n'
                '    {\n'
                '        .longopt_id = OPT_RECORD_FORMAT,\n'
                '        .longopt = "record-format",',
            "            case OPT_RECORD_FORMAT:":
                "            case OPT_EXPORT_FD: {\n"
                "                static char tdc_fd_target[32];\n"
                "                snprintf(tdc_fd_target, sizeof(tdc_fd_target), \"tdc-fd:%s\", optarg);\n"
                "                opts->record_filename = tdc_fd_target;\n"
                "                opts->record_format = SC_RECORD_FORMAT_MKV;\n"
                "                opts->video_playback = false;\n"
                "                opts->audio_playback = false;\n"
                "                opts->control = false;\n"
                "                break;\n"
                "            }\n"
                "            case OPT_RECORD_FORMAT:",
        },
        "cli.c --export-fd",
    )

    print(f"Prepared patched Linux scrcpy-tdc source tree at {out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
