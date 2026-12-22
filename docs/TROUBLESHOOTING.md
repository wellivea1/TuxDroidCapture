# Troubleshooting

Most connection or device issues can be diagnosed directly inside the app using **Outputs → Test input** or the **Diagnostics** tab (`Ctrl+4`).

---

## Phone is not listed

- **Check USB debugging:** On Android, open **Developer options** and confirm **USB debugging** is enabled.
- **Check the cable:** Charge-only USB cables do not carry ADB data. Try another cable or USB port.
- **Check authorization:** If your phone appears as **Unauthorized**, unlock your phone screen and tap **Allow** on the RSA fingerprint dialog.
- **Refresh:** Press <kbd>F5</kbd> in TuxDroid Capture to rescan devices.

---

## Wireless phone does not appear automatically

- **Same network:** Confirm both your Linux desktop and Android phone are on the same LAN/Wi-Fi subnet (guest Wi-Fi networks often block device-to-device traffic).
- **Avahi / mDNS firewall:** TuxDroid Capture uses Avahi and ADB mDNS for automatic nearby discovery. Check that `avahi-daemon` is running and UDP port `5353` (`mdns`) is allowed on your active firewall zone. On openSUSE / Fedora (`firewalld`):
  ```bash
  sudo firewall-cmd --add-service=mdns --permanent && sudo firewall-cmd --reload
  ```
- **Firewall for pairing & connect:** Android Wireless Debugging uses dynamic high TCP ports on your local network.
- **ADB daemon ownership:** Make sure the `adb` server is running under your normal desktop user (not `root`), otherwise `adb` looks in `/root/.android/adbkey` instead of `~/.android/adbkey`. To reset it:
  ```bash
  sudo adb kill-server && adb start-server
  ```
- **Fallback:** Use **Devices → Manual IP:port** to enter the IP address and port shown on your phone's **Wireless debugging** screen directly.

---

## Phone says *"QR code contains incorrect Wi-Fi password"*

- **Use the Developer Options QR scanner, not the regular Camera app:** Android's Wireless Debugging QR codes use the `WIFI:T:ADB;...` format. Scanning them with the regular Camera app or Quick Settings QR tile triggers Android's Wi-Fi network joiner, which displays *"QR code contains incorrect Wi-Fi password"* (notably on Google Pixel phones).
- On your phone, open **Settings → System → Developer options → Wireless debugging → Pair device with QR code** and scan the QR code from that screen instead.

---

## Camera doesn't show up in Discord, Zoom, or a browser

1. Click **Test input** in TuxDroid Capture's **Outputs** bar and test **TuxDroid Camera**.
   - If the local test passes, PipeWire is publishing video properly and the receiving app either needs a restart or only reads V4L2 devices.
2. If the app only lists `/dev/video*` devices, enable the optional **v4l2loopback** compatibility output—see [Compatibility & V4L2](COMPATIBILITY.md#optional-v4l2loopback-bridge-for-legacy-apps).
3. For Flatpak apps, verify camera portal permissions in your desktop settings or Flatseal.

---

## Audio is silent or choppy

- Confirm **Capture → Audio → Source** is set to **Phone microphone** (not **Off**).
- Check that **Mute** (<kbd>Ctrl</kbd>+<kbd>M</kbd>) is unchecked in the **Outputs** bar.
- Use **Outputs → Test input** to verify **TuxDroid Microphone** receives live audio levels locally.
- In **Settings**, try switching pacing between **Smooth** and **Minimum latency** if your wireless connection has jitter.

---

## Reading Diagnostics & resetting config

- Open the **Diagnostics** tab (`Ctrl+4`) to inspect the live pipeline stages, renderer backend (Vulkan, OpenGL/EGL, or CPU), frame timings, and recent event log.
- You can copy diagnostic logs directly from the **Diagnostics** page—pairing codes and wireless secrets are automatically redacted.
- User settings are stored at `~/.config/tuxdroid-capture/config.toml`.

---

**Related:** [Quickstart](QUICKSTART.md) · [Compatibility](COMPATIBILITY.md) · [Controls](CONTROLS.md) · [Back to README](../README.md)
