# Quickstart Guide

Get your Android phone streaming into your Linux video and voice apps in a few minutes.

---

## Before you begin

- **Linux desktop** running **PipeWire** (standard on modern openSUSE, Fedora, Ubuntu, Arch, and KDE/GNOME desktops)
- **Android phone** with **Developer options** enabled:
  1. Open **Settings → About phone** and tap **Build number** 7 times.
  2. Open **Settings → System → Developer options**.
- **TuxDroid Capture** installed (see [Building & installing from source](BUILDING.md) if you are compiling locally)

---

## 1. Connect your phone

### Option A: USB (fastest setup)

1. Enable **USB debugging** in Android **Developer options**.
2. Plug your phone into your Linux computer with a data-capable USB cable.
3. Tap **Allow** on the phone's *"Allow USB debugging?"* prompt (check **Always allow from this computer** to skip the prompt next time).
4. Open **TuxDroid Capture**. When a single authorized phone is connected, it is selected automatically—capture never starts until you click **Start Capture**.

### Option B: Wireless (no cable required)

Make sure your phone and Linux PC are on the same local network, then open the **Devices** tab (`Ctrl+2`).

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="images/app-devices-dark.png">
    <img src="images/app-devices-light.png" alt="TuxDroid Capture Devices page showing connected devices and nearby wireless discovery" width="880">
  </picture>
</p>

1. On your Android phone, open **Developer options → Wireless debugging** and toggle it **On**.
2. Choose whichever pairing method you prefer:
   - **Pair with QR (recommended):** Click **Pair with QR** in TuxDroid Capture, then on your phone open **Developer options → Wireless debugging → Pair device with QR code** (do not use the regular Camera app) and scan the code shown in the popover.
   - **6-digit pairing code:** Tap **Pair device with pairing code** on your phone. Your phone appears automatically under **Nearby wireless phones**—enter the 6-digit code inline and click **Pair & Connect**.
   - **Manual IP & port:** Expand **Manual IP:port** if mDNS discovery is blocked on your network.

> [!TIP]
> Pairing credentials are held in memory only while pairing runs—they are never written to logs, command lines, or config files.

---

## 2. Start capture

1. Switch to the **Capture** tab (`Ctrl+1`).
2. Choose **Camera** (to use your phone's lenses) or **Screen** (to share your phone's display).
3. To use the phone mic, set **Source settings → Audio → Source** to **Phone microphone** before starting. Enabling a mixer channel alone cannot start Android audio capture.
4. Click **Start Capture**.
5. To keep your choices for next time, click **Save settings** under the source settings.

---

## 3. Set your audio mix

Open **Mixer** (`Ctrl+5`). The initial **Default** scene contains the phone microphone. For phone audio alone, leave it selected.

To include a supported USB piano, choose **New scene**, keep **Copy current mix** checked and give the scene a name. Select **Add input → Roland Digital Piano** and click **Unmute** on that channel. Set the gain and press **Ctrl+S** to save. The [mixer guide](MIXER.md) explains A/V delay and scene shortcuts.

## 4. Select TuxDroid in your Linux apps

Select the virtual microphone to hear all the mixer channels. Selecting the piano or a physical microphone directly bypasses mixer gain, mute and delay.

| App | Camera selection | Microphone selection |
|---|---|---|
| **Discord** | Settings → Voice & Video → **TuxDroid Camera** | Input Device → **TuxDroid Microphone** |
| **OBS Studio** | Add **Video Capture Device (PipeWire)** → **TuxDroid Camera** | Add **Audio Input Capture (PipeWire)** → **TuxDroid Microphone** |
| **Firefox / Chromium** | Site camera picker → **TuxDroid Camera** | Site microphone picker → **TuxDroid Microphone** |
| **Zoom / Meet / Teams** | Video settings → **TuxDroid Camera** | Microphone settings → **TuxDroid Microphone** |

> [!NOTE]
> Want to verify the stream locally before joining a call? Click **Test input** in the bottom **Outputs** bar to run the built-in local PipeWire receiver check on **TuxDroid Camera** or **TuxDroid Microphone**.

---

**Next:** [Controls & shortcuts](CONTROLS.md) · [App compatibility & V4L2](COMPATIBILITY.md) · [Troubleshooting](TROUBLESHOOTING.md) · [Back to README](../README.md)
