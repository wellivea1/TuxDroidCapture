# Controls, Image Quality & Shortcuts

TuxDroid Capture separates **live adjustments** (which apply immediately without dropping your call) from **source changes** (which restart the capture stream cleanly).

---

## Live controls (instant, no restart)

| Control | Where to find it | What it does |
|---|---|---|
| **Zoom (`1.0×`–`8.0×`)** | Scroll over preview, or `−` / `%` / `+` buttons | Zooms smoothly toward the cursor on both preview and virtual camera output |
| **Pan** | Click and drag on preview (when zoomed) | Repositions the framed region live; double-click or press <kbd>0</kbd> to reset |
| **Rotation & Mirror** | **Capture → Live Transform** | Rotates `0°` / `90°` / `180°` / `270°` and flips horizontally or vertically |
| **Framing** | **Capture → Live Transform** | Switches between **Fit** (letterbox), **Fill** (crop to fill), and **Stretch** |
| **Hide preview** | Preview header **Hide** or <kbd>Ctrl</kbd>+<kbd>Shift</kbd>+<kbd>P</kbd> | Collapses the preview pane to save screen space while virtual output keeps streaming |
| **Mute microphone** | Outputs bar **Mute** or <kbd>Ctrl</kbd>+<kbd>M</kbd> | Immediately gates **TuxDroid Microphone** to digital silence |

---

## Mixer controls

Open **Mixer** with **Ctrl+5**. The scene selector recalls a saved mix, **New scene** copies the current settings or starts empty, and **…** beside it provides rename, duplicate, revert and delete. A dot marks unsaved changes.

| Control | Effect |
|---|---|
| Input **Mute** and **Gain** | Adjust one source in the mix. Newly added inputs start muted. |
| Input **… → Input delay** | Add up to 500 ms to a single channel. |
| **Output → Mute all** | Silence the full mix. Recalling a scene preserves master mute. |
| **A/V sync → Delay** | Delay audio or video by up to 2,000 ms. Reset preserves input delays. |
| **Agent access → Session limit** | Check to enable a shared 1–60 minute timer. Uncheck for no time limit. |

See [Mixer and agent monitoring](MIXER.md) for the command line, routing, sync calibration and access controls.

## Scaling filters & pacing

Configure defaults in **Settings** (`Ctrl+3`) or tune preview and output scaling independently:

| Scaling filter | Best for |
|---|---|
| **EWA Lanczos Sharp** *(default)* | Crisp camera feeds and clean fine detail |
| **Lanczos 3** | Balanced sharpness when heavily downscaling |
| **Bilinear** | Ultra-lightweight smoothing |
| **Nearest** | Pixel-art, retro games, or sharp integer phone screens |

| Pacing mode | Behavior |
|---|---|
| **Smooth** *(default)* | Steady frame pacing for video calls and recordings |
| **Minimum latency** | Prioritizes the freshest frame for live demos and screen mirroring |

---

## Privacy behavior

- **Stopping capture** immediately replaces **TuxDroid Camera** with a neutral stopped slate, clears the preview, and switches **TuxDroid Microphone** to silence.
- **Muting the microphone** silences the virtual audio stream immediately without cutting off video.
- **[Agent monitoring](MIXER.md)** starts off. Granted permissions persist across sessions. Authorized samples may reach a hosted model through the adapter. **Revoke all** clears saved grants.

---

## Keyboard shortcuts

### Global navigation & capture

| Shortcut | Action |
|---|---|
| <kbd>Ctrl</kbd>+<kbd>1</kbd> … <kbd>4</kbd> *(or <kbd>Alt</kbd>+<kbd>1</kbd> … <kbd>4</kbd>)* | Switch between **Capture**, **Devices**, **Settings**, and **Diagnostics**. Use Ctrl for these pages while Mixer is open. |
| <kbd>Ctrl</kbd>+<kbd>5</kbd> | Open **Mixer** |
| <kbd>Alt</kbd>+<kbd>1</kbd> … <kbd>9</kbd> | Recall a scene in Mixer |
| <kbd>Ctrl</kbd>+<kbd>S</kbd> | Save the current scene in Mixer |
| <kbd>Ctrl</kbd>+<kbd>M</kbd> | Toggle **TuxDroid Microphone** mute |
| <kbd>Ctrl</kbd>+<kbd>Shift</kbd>+<kbd>P</kbd> | Show or hide the output preview |
| <kbd>Ctrl</kbd>+<kbd>Enter</kbd> | Stop or restart an active capture session |
| <kbd>Alt</kbd>+<kbd>D</kbd> / <kbd>Alt</kbd>+<kbd>V</kbd> / <kbd>Alt</kbd>+<kbd>A</kbd> | Jump focus to **Device**, **Video**, or **Audio** controls |
| <kbd>F5</kbd> | Refresh connected devices and wireless discovery |
| <kbd>F1</kbd> | Show keyboard shortcuts reference |

### Preview canvas (when focused)

| Shortcut | Action |
|---|---|
| <kbd>+</kbd> / <kbd>-</kbd> | Zoom in / zoom out |
| <kbd>0</kbd> | Reset zoom to `100%` |
| <kbd>←</kbd> <kbd>→</kbd> <kbd>↑</kbd> <kbd>↓</kbd> | Pan the zoomed frame |

---

**Related:** [Quickstart](QUICKSTART.md) · [Compatibility](COMPATIBILITY.md) · [Troubleshooting](TROUBLESHOOTING.md) · [Back to README](../README.md)
