# Compatibility: PipeWire, Flatpak & V4L2

TuxDroid Capture publishes native **PipeWire** devices by default so you don't need kernel modules or root privileges for modern Linux apps.

---

## Native PipeWire outputs (default)

When TuxDroid Capture is running, it exposes two user-session PipeWire sources:

| Display name | PipeWire node name | Media type |
|---|---|---|
| **TuxDroid Camera** | `tuxdroid.camera` | Virtual camera (`Video/Source`) |
| **TuxDroid Microphone** | `tuxdroid.microphone` | 48 kHz stereo virtual microphone (`Audio/Source`) |

This works out of the box with PipeWire-capable browsers (Firefox, Chromium/Chrome with PipeWire camera support), OBS Studio, KDE/GNOME camera apps, and modern Electron apps.

### Mixer and monitoring

The [Mixer](MIXER.md) combines supported sources into the existing `tuxdroid.microphone` output. A receiver can request a different channel count or apply its own processing. Choosing a hardware input directly bypasses the mix. Agent observations cover the local PipeWire outputs. Check the receiving application separately for V4L2 video, noise suppression or network delay.

### Browsers & Flatpak apps

- **Chromium / Chrome:** Ensure the PipeWire camera backend is enabled (`chrome://flags/#enable-webrtc-pipewire-capturer` on older builds; enabled automatically on recent versions).
- **Flatpak apps:** Flatpak sandboxes access PipeWire cameras through the **XDG Desktop Portal** (`xdg-desktop-portal`). If an app cannot see **TuxDroid Camera**, verify `xdg-desktop-portal` is running for your desktop (KDE or GNOME) and that the app has camera permission in Flatseal or system settings.

---

## Optional `v4l2loopback` bridge (for legacy apps)

Some older Linux apps, Wine/Proton titles, or legacy Electron builds only enumerate `/dev/video*` V4L2 devices and ignore PipeWire camera sources. TuxDroid Capture includes an optional **v4l2loopback** compatibility output.

### 1. Load a loopback camera device

Install the `v4l2loopback` kernel module from your distribution and create a virtual device:

```bash
sudo modprobe v4l2loopback devices=1 video_nr=10 card_label="TuxDroid Camera" exclusive_caps=1
```

> [!TIP]
> `exclusive_caps=1` is important—browsers and Discord require it so the loopback device advertises itself cleanly as a webcam source rather than an output sink.

### 2. Enable it in TuxDroid Capture

1. Open **Settings → Outputs** (`Ctrl+3`).
2. Toggle **Enable v4l2loopback** on.
3. Expand **Loopback inventory** to confirm your `/dev/video*` device is detected and select it.
4. Click **Save settings**.

Your PipeWire **TuxDroid Camera** continues working alongside the `/dev/video*` bridge.

---

**Related:** [Quickstart](QUICKSTART.md) · [Troubleshooting](TROUBLESHOOTING.md) · [Building from source](BUILDING.md) · [Back to README](../README.md)
