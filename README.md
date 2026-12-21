# TuxDroid Capture

Native GNU/Linux utility for streaming an Android phone's camera, screen, and microphone over USB or wireless ADB into Linux **PipeWire** virtual camera (`tuxdroid.camera`) and microphone (`tuxdroid.microphone`) sources, with optional `v4l2loopback` compatibility output.

## Key Design Principles
- **PipeWire-first virtual devices:** Publishes `Video/Source` (`TuxDroid Camera`) and 48 kHz stereo `Audio/Source` (`TuxDroid Microphone`) with `SPA_DATA_MemFd` baseline interoperability and hardware GPU acceleration (Vulkan + EGL/GLES fallback).
- **Zero-leak RT privacy gates:** Stopping capture immediately revokes publication eligibility, clears the preview mailbox to black, switches virtual camera output to a neutral pre-rendered slate, and gates virtual microphone output to digital silence inside the RT callback with zero speech tail.
- **Unified wireless discovery & QR pairing:** Correlates Avahi and ADB mDNS advertisements into unified nearby phone cards with one-click Connect, inline 6-digit Pair & Connect, and QR pairing—never writing credentials to CLI arguments, logs, or config files.
- **Clean architecture & separation:** Strict C17 contract headers (`include/tdc/`), deterministic main-context state reducer (`src/core/`), flat utilitarian GTK4 UI (`src/ui/`, `data/style.css`), and isolated Linux OS/media/output subsystems (`src/platform/`, `src/device/`, `src/media/`, `src/render/`, `src/output/`).

## Build & Test (openSUSE Tumbleweed)

```bash
# 1. Build TuxDroid Capture + SPIR-V shaders and run full test suite
meson setup build/meson
ninja -C build/meson
meson test -C build/meson --print-errorlogs

# 2. Fetch pinned upstream scrcpy v5.1 + Android API 37 build tools and build
#    managed scrcpy-tdc client + scrcpy-server-tdc (TDC physical camera API 1)
./scripts/fetch-upstream-tools.sh

# 3. Launch TuxDroid Capture
./build/meson/tuxdroid-capture
```

## Documentation
- [ARCHITECTURE.md](ARCHITECTURE.md) — Full GNU/Linux architecture, pipeline, threading, and phasing plan.
- [docs/UI_SPEC.md](docs/UI_SPEC.md) — Native GTK4 UI/UX design specification and invariant matrix.
- [IMPLEMENTATION_SPLIT.md](IMPLEMENTATION_SPLIT.md) — Module ownership and frozen C17 header contracts.
