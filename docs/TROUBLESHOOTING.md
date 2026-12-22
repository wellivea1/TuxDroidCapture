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

## Video stutters

- In **Settings**, use **Smooth** pacing. It estimates the frame interval from the source timestamps and buffers recurring transport, decode and rendering delays. It adapts to bursty Wi-Fi and lets isolated stalls age out without holding the buffer at the worst observed delay.
- **Balanced** covers about 95% of recent frames and waits at most half a frame longer than a typical one needs. Use it over USB when **Smooth** feels too slow. It cannot hide Wi-Fi bursts.
- **Minimum latency** publishes each ready picture immediately when the scene has no video delay. USB and Wi-Fi arrival gaps can still reach the receiver. If the scene already delays video for A/V sync, TuxDroid uses that time to absorb jitter. The local preview stays immediate. Audio-only delays do not activate the video queue.
- Check that the app is an optimized build. Build folders created before December 2026 are not. See [Building](BUILDING.md).
- Check the camera rate, preferred output rate and receiving app separately. TuxDroid offers the preferred size and rate to new PipeWire connections. A receiver can choose a different format, and an active receiver keeps its negotiated format until it disconnects. A 60 fps camera can feed a 30 fps stream. A camera delivering 59.5 fps on a 60 Hz display also causes a repeated refresh about every two seconds, even when every source picture reaches the virtual camera.
- If a V4L2 consumer keeps all its buffers busy, TuxDroid retries at publication and skips that output picture if necessary. The preview and PipeWire continue running.

### Measuring a hitch

Turn on **Diagnostics → Timing trace** and choose a fresh folder, or start the app with `TDC_TIMING_TRACE=<folder>`. Connect a receiver and let capture run for at least 20 seconds. Traces contain numeric timestamps, frame IDs and counters. They contain no pictures or sound.

From the project root, replace `TRACE` with that folder and run the following command to generate `timing-summary.json`. The default analysis skips two seconds of warmup. Use `--warmup 0` to inspect startup.

```sh
python3 scripts/plot-timing.py --capture TRACE/capture.csv --out TRACE/report --fps 60
```

Add `--preview TRACE/preview.csv` for display timings and charts when the preview is visible. Chart rendering uses NumPy and Matplotlib. Set `--fps` to the reference rate you want to compare against.

| Measurement | What it shows |
| --- | --- |
| `packet_interval` and `source_pts_interval` | Host arrivals versus source timing. Large arrival gaps with steady source timestamps indicate a burst between capture and decoding. |
| `packet_to_publish` | Host time from packet arrival to the pacing tick for that picture, before any intentional video delay. |
| `packet_to_output` | Host time from the original picture’s arrival through the scene delay to output handoff. The report matches `output_frame` to the original `frame` in the same session. |
| `output_interval`, `output_repeats`, `output_skipped_frames` | Spacing and picture continuity at successful output handoffs. Changes to the sync setting and memory limits at large resolutions can also change picture continuity. |
| `preview_interval` | Intervals between confirmed display presentations. |

The handoff timestamp is recorded when at least one virtual output accepts the picture. With scene video delay enabled, rows can arrive later because the trace follows each picture through delivery. Stopping capture or changing the output format discards pending pictures. A receiving app can buffer, repeat or discard frames afterward. Phone encoding, USB transit before packet arrival and the receiving app’s display delay are outside the host latency measurements.

---

## Audio is silent or choppy

- For phone audio, choose **Capture → Audio → Source → Phone microphone** and restart capture if requested. A phone channel can be present in Mixer while Android audio capture is off.
- Select **TuxDroid Microphone** in the receiving app. Mixer meters move whenever a source is connected, so a moving meter does not prove that the app is listening.
- Open **Mixer** with **Ctrl+5**. Unmute the relevant inputs. If a channel shows **Disconnected** or **Turned off**, use **Refresh routes**. If the piano keeps turning off, look for a second `pipewire` or `wireplumber` process holding the sound card, stop it and replug the piano. Test a USB piano with played notes. An internal metronome may be audible in the room but absent from the USB stream.
- Check that **Mute** (<kbd>Ctrl</kbd>+<kbd>M</kbd>) is unchecked in the **Outputs** bar.
- Use **Outputs → Test input** to verify **TuxDroid Microphone** receives live audio levels locally.
- In **Settings**, use **Smooth** pacing if your wireless connection has jitter. **Balanced** and **Minimum latency** let Wi-Fi bursts through.

---

## Audio and video are out of sync

If the sound comes first, delay **Audio**. If motion comes first, delay **Video**. When just one input is early, use its **… → Input delay**. Check the result in the receiving app because the framing preview precedes the video delay. For automatic checks, try three or more separated claps in a still, well-lit frame. A small blinking LED can be hard to detect.

## The agent cannot see or hear the stream

1. Confirm that the adapter path belongs to the running build with `codex mcp get tuxdroid`. Try **test_transport** in a fresh agent session.
2. Ask the agent to call **connect**. Start capture and open **Mixer → Agent access**. Confirm the relevant grants are enabled and the optional session timer has not expired.
3. Check master mute and the scene's inputs. Switching scenes clears isolated input grants. If Discord uses a different route, the agent can only verify the local TuxDroid outputs.

See [Mixer and agent monitoring](MIXER.md) for access, measurement limits and examples.

## Reading Diagnostics & resetting config

- Open the **Diagnostics** tab (`Ctrl+4`) to inspect the live pipeline stages, renderer backend (Vulkan, OpenGL/EGL, or CPU), frame timings, and recent event log.
- You can copy diagnostic logs directly from the **Diagnostics** page—pairing codes and wireless secrets are automatically redacted.
- The default configuration directory is `~/.config/tuxdroid-capture/`. General settings use `config.toml`, scenes use `scenes.json`, the last scene uses `mixer.json`, and permissions use `agent-access.json`. Use **Revoke all** to clear permissions independently of the general configuration.

---

**Related:** [Quickstart](QUICKSTART.md) · [Compatibility](COMPATIBILITY.md) · [Controls](CONTROLS.md) · [Back to README](../README.md)
