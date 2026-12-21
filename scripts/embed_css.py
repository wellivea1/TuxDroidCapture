#!/usr/bin/env python3
"""Generate a C17 string literal header from data/style.css (ISO C17 safe)."""
import sys
from pathlib import Path


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: embed_css.py <input.css> <output.h>\n")
        return 2

    src = Path(sys.argv[1]).read_bytes()
    out = Path(sys.argv[2])

    lines = [
        "#ifndef TDC_EMBEDDED_STYLE_H",
        "#define TDC_EMBEDDED_STYLE_H",
        "",
        "/* Auto-generated from data/style.css; do not edit manually. */",
        "static const unsigned char tdc_embedded_style_bytes[] = {",
    ]

    # Emit as byte array + trailing NUL so we never hit ISO C17's 4095-char string literal limit!
    row = []
    for b in src:
        row.append(f"0x{b:02x}")
        if len(row) == 16:
            lines.append("    " + ", ".join(row) + ",")
            row = []
    row.append("0x00")
    lines.append("    " + ", ".join(row))
    lines.extend([
        "};",
        "",
        "static const char *tdc_embedded_style_css(void)",
        "{",
        "    return (const char *)tdc_embedded_style_bytes;",
        "}",
        "",
        "#endif",
        "",
    ])

    out.write_text("\n".join(lines), encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
