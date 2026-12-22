# Building, Testing & Packaging

Developer instructions for compiling **TuxDroid Capture** from source on GNU/Linux (primary reference target: **openSUSE Tumbleweed**).

---

## Requirements

| Category | Packages / versions |
|---|---|
| Mixer | Shared CPython 3 runtime, PyGObject for GTK4, Pycairo with the GI Cairo bridge, PipeWire tools including `pw-dump`. On openSUSE install `python3-devel python3-gobject-cairo python3-pycairo pipewire-tools`. See [Mixer setup](MIXER.md). |
| Toolchain | `gcc` (C17), `meson >= 1.0`, `ninja`, `pkg-config`, `python3` |
| UI & graphics | `gtk4 >= 4.16`, `glib-2.0 >= 2.74`, `gio-2.0 >= 2.74`, `cairo`, `pangocairo` |
| Media & GPU | `libpipewire-0.3 >= 1.0`, `libavcodec`, `libavutil`, `libswresample`, `vulkan`, `egl`, `glesv2`, `shaderc` (`glslc`) |
| Discovery & runtime | `avahi-client`, `avahi-glib`, `android-tools` (`adb`), `pipewire` |
| Android server build | JDK (`javac`), `curl`, `unzip` (used by `scripts/fetch-upstream-tools.sh`) |

---

## Build from source

```bash
# 1. Configure and compile TuxDroid Capture + SPIR-V shaders
meson setup build/meson
ninja -C build/meson

# 2. Fetch pinned upstream scrcpy v5.1 + Android API 37 build tools and build
#    managed scrcpy-tdc client + scrcpy-server-tdc (physical camera extension)
./scripts/fetch-upstream-tools.sh

# 3. Launch TuxDroid Capture
./build/meson/tuxdroid-capture
```

New build folders are optimized (`debugoptimized`). Older ones keep their previous setting, which was unoptimized. Switch such a folder once, then compile again:

```sh
meson configure build/meson -Dbuildtype=debugoptimized
```

### Meson build options

Key feature toggles defined in [`meson_options.txt`](../meson_options.txt):

| Option | Default | Description |
|---|---|---|
| `ui` | `auto` | GTK4 desktop UI (`gtk4 >= 4.16`) |
| `pipewire` | `auto` | PipeWire virtual camera & microphone outputs |
| `ffmpeg` | `auto` | FFmpeg video decode & audio resampling |
| `vulkan` | `auto` | Vulkan + SPIR-V GPU composition |
| `egl` | `auto` | OpenGL/EGL GPU composition fallback |
| `avahi` | `auto` | Native Avahi mDNS wireless discovery |
| `v4l2` | `auto` | Optional `v4l2loopback` video sink |
| `tests` | `true` | Unit, shader, UI layout, and E2E tests |

---

## Running the test suite

Build the managed client and server in step 2 first. The `linux-backend-controller-live` test checks that the executable can find both helpers from a different working directory. A desktop-only Meson build leaves them out.

The full suite uses a working PipeWire session and a display for the GTK tests. For the isolated agent test, install Xvfb, WirePlumber, PipeWire tools and `dbus-run-session`.

```bash
# C unit, shader, PipeWire, and UI layout tests
meson test -C build/meson --print-errorlogs

# Python timing & telemetry verification
python3 -m unittest discover -s tests -p 'test_*.py' -v

# Test the GTK mixer and MCP adapter in three isolated app sessions
./scripts/test-agent-monitor.sh build/meson
```

> [!NOTE]
> `ui-layout-geometry` requires a display (`DISPLAY` or `WAYLAND_DISPLAY`, or headless `Xvfb`) and skips automatically (`77`) in headless environments without a display server.

---

## Mixer installation

For a source run, Meson copies the Python modules into `build/meson/src/agent/`. After changing a module, rebuild and restart the app. The command line entry point is `build/meson/src/agent/scene.py`. A packaged install places `tdcctl` in the binary directory and the Python modules under `share/tuxdroid-capture/agent/`. Register the matching adapter using the [agent setup instructions](MIXER.md#connect-astra).

## Packaging & technical docs

- **openSUSE RPM spec:** [`packaging/tuxdroid-capture.spec`](../packaging/tuxdroid-capture.spec)
- **System architecture:** [`ARCHITECTURE.md`](../ARCHITECTURE.md)
- **UI design specification:** [`docs/UI_SPEC.md`](UI_SPEC.md)
- **UI layout template & geometry gates:** [`docs/UI_TEMPLATE.md`](UI_TEMPLATE.md)
- **Module ownership & frozen C17 headers:** [`IMPLEMENTATION_SPLIT.md`](../IMPLEMENTATION_SPLIT.md)
- **Third-party notices:** [`THIRD_PARTY_NOTICES.md`](../THIRD_PARTY_NOTICES.md)

---

[Back to README](../README.md)
