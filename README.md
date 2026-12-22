<h1 align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/branding/b-tux-droid/banner-dark.svg">
    <img src="docs/branding/b-tux-droid/banner-light.svg" alt="TuxDroid Capture" width="1200">
  </picture>
</h1>

<p align="center">
  <strong>Your Android camera, screen, and microphone — right in your Linux input menu.</strong>
</p>

<p align="center">
  <a href="docs/QUICKSTART.md"><strong>Get started</strong></a>
  ·
  <a href="docs/MIXER.md">Mixer &amp; sync</a>
  ·
  <a href="docs/CONTROLS.md">Controls &amp; shortcuts</a>
  ·
  <a href="docs/COMPATIBILITY.md">PipeWire &amp; V4L2</a>
  ·
  <a href="docs/TROUBLESHOOTING.md">Troubleshooting</a>
  ·
  <a href="docs/BRANDING.md">Branding options</a>
</p>

---

Point your phone's rear camera at a desk project. Switch to the front camera for a video call. Share your phone screen to walk someone through a mobile app.

**TuxDroid Capture** is a native Linux desktop app that turns your Android phone into a standard **TuxDroid Camera** and **TuxDroid Microphone** through PipeWire—ready for Discord, OBS Studio, browsers, and conferencing apps with no cloud accounts or external virtual cables.

<p align="center">
  <a href="docs/images/app-capture-dark.png">
    <picture>
      <source media="(prefers-color-scheme: dark)" srcset="docs/images/app-capture-dark.png">
      <img src="docs/images/app-capture-light.png" alt="TuxDroid Capture window showing output preview, source controls, and PipeWire outputs" width="980">
    </picture>
  </a>
  <br>
  <sub>Native GTK4 interface in dark and light appearance.</sub>
</p>

## How it works

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/images/how-it-works-dark.svg">
    <img src="docs/images/how-it-works-light.svg" alt="Android phone connects over USB or Wireless ADB to TuxDroid Capture, publishing TuxDroid Camera and TuxDroid Microphone for Discord, OBS, and browsers" width="980">
  </picture>
</p>

| What you want to share | Source in TuxDroid Capture | Select in your Linux app |
|---|---|---|
| A face, a room, or an overhead shot | **Camera** *(rear, front, or specific lens)* | **TuxDroid Camera** |
| What's happening on your phone | **Screen** | **TuxDroid Camera** |
| Voice and optional USB piano in 48 kHz stereo | **Mixer** | **TuxDroid Microphone** |

> [!TIP]
> Checking your framing or audio before joining a call? Click **Test input** in the bottom **Outputs** bar to verify **TuxDroid Camera** and **TuxDroid Microphone** locally inside the app.

## Connect in seconds

| USB | Wireless |
|---|---|
| Plug in your phone and approve USB debugging. | Keep your phone and PC on the same local network. |
| A single authorized phone is pre-selected automatically. | Nearby phones appear automatically in **Devices**. |
| Capture only begins when you click **Start Capture**. | **Connect** in one click, enter a **6-digit code**, or **Pair with QR**. |

**[Follow the quickstart guide →](docs/QUICKSTART.md)** — USB debugging, QR & wireless pairing, and selecting TuxDroid in Discord, OBS, and browsers.

## Make the shot yours

Adjust your framing and image quality live without dropping your call:

| Control | What you can do live |
|---|---|
| **Zoom & pan** | Scroll `1.0×`–`8.0×` toward the cursor and drag to reposition; double-click to reset |
| **Rotate & mirror** | Turn `0°` / `90°` / `180°` / `270°` and flip horizontally or vertically |
| **Framing** | Switch between **Fit**, **Fill**, and **Stretch** |
| **Pacing** | Choose **Smooth** for steady video calls, **Balanced** for low delay over USB, or **Minimum latency** for live screen demos |
| **Hide preview** | Reclaim window space while your virtual camera keeps streaming |
| **Appearance** | Follow your **System** theme or choose **Light** or **Dark** |

<details>
<summary><strong>Live scaling filters</strong></summary>

<br>

Switch between four scaling filters on the fly:

- **EWA Lanczos Sharp** *(default)* — crisp camera feeds and fine detail
- **Lanczos 3** — clean detail under heavier downscaling
- **Bilinear** — smooth, lightweight scaling
- **Nearest** — razor-sharp pixels for retro games and UI captures

[Explore all live controls and settings →](docs/CONTROLS.md)

</details>

## Mix audio and sync it to the picture

Press **Ctrl+5** to open **Mixer**. Start with the phone microphone, add a supported Roland USB piano or laptop mic, and save the balance as a scene. Select **TuxDroid Microphone** in the receiving app to hear the combined mix.

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/images/app-mixer-dark.png">
    <img src="docs/images/app-mixer-light.png" alt="Mixer with a custom voice and piano scene, individual gains, output limiter and A/V sync controls" width="980">
  </picture>
</p>

Switch scenes with **Alt+1–9** while Mixer is open. Delay an early signal in **A/V sync**, or adjust one input independently. The [mixer guide](docs/MIXER.md) covers scenes, the `tdcctl` command and optional agent monitoring.

## Stay in control

- **Mute** gates **TuxDroid Microphone** to digital silence immediately.
- **Stop** clears the preview and replaces **TuxDroid Camera** with a neutral stopped slate.
- **Agent access starts off.** TuxDroid remembers permissions across restarts. The session timer is optional and starts unchecked. Authorized audio and images may reach a hosted model. Use **Mixer → Agent access → Revoke all** to clear grants.
- **Wireless pairing codes** stay out of logs and saved settings.

> [!IMPORTANT]
> Hiding the preview saves screen space while capture continues. Use **Stop** whenever you finish sharing.

## At your fingertips

| Shortcut | Action |
|---|---|
| <kbd>Ctrl</kbd>+<kbd>5</kbd> | Open Mixer |
| <kbd>Ctrl</kbd>+<kbd>M</kbd> | Mute or restore the mixed output |
| <kbd>Ctrl</kbd>+<kbd>Shift</kbd>+<kbd>P</kbd> | Show or hide the preview |
| <kbd>Ctrl</kbd>+<kbd>Enter</kbd> | Stop or restart active capture |
| <kbd>F5</kbd> | Refresh connected &amp; nearby devices |
| <kbd>F1</kbd> | Show keyboard shortcuts |

<details>
<summary><strong>Navigation &amp; preview shortcuts</strong></summary>

<br>

| Shortcut | Action |
|---|---|
| <kbd>Ctrl</kbd>+<kbd>1</kbd>–<kbd>4</kbd> or <kbd>Alt</kbd>+<kbd>1</kbd>–<kbd>4</kbd> | Open Capture, Devices, Settings or Diagnostics. In Mixer, **Alt+1–9** recalls scenes. |
| <kbd>Alt</kbd>+<kbd>D</kbd> / <kbd>Alt</kbd>+<kbd>V</kbd> / <kbd>Alt</kbd>+<kbd>A</kbd> | Jump to **Device**, **Video**, or **Audio** controls |
| <kbd>+</kbd> / <kbd>-</kbd> / <kbd>0</kbd> | Zoom preview in, zoom out, or reset to `100%` |
| <kbd>←</kbd> <kbd>→</kbd> <kbd>↑</kbd> <kbd>↓</kbd> | Pan zoomed preview |

[Full controls &amp; shortcuts reference →](docs/CONTROLS.md)

</details>

## Guides & help

| I want to… | Read |
|---|---|
| Set up my phone over USB or Wireless QR | [Quickstart guide](docs/QUICKSTART.md) |
| Mix inputs, save scenes, sync audio and set agent permissions | [Mixer and monitoring](docs/MIXER.md) |
| Fine-tune zoom, scaling, audio, and shortcuts | [Controls &amp; shortcuts](docs/CONTROLS.md) |
| Use PipeWire, Flatpak portals, or legacy V4L2 apps (`v4l2loopback`) | [Compatibility guide](docs/COMPATIBILITY.md) |
| Fix a missing device, audio issue, or check **Diagnostics** | [Troubleshooting](docs/TROUBLESHOOTING.md) |

---

<details>
<summary><strong>For developers: building, architecture &amp; visual identity</strong></summary>

<br>

Technical documentation, build steps, and design specifications live in dedicated guides:

- [Building, testing &amp; openSUSE packaging](docs/BUILDING.md)
- [System architecture](ARCHITECTURE.md)
- [UI specification](docs/UI_SPEC.md) &amp; [UI layout template](docs/UI_TEMPLATE.md)
- [Module ownership &amp; header contracts](IMPLEMENTATION_SPLIT.md)
- [Vector branding options &amp; comparison sheet](docs/BRANDING.md)
- [License (GNU GPLv3)](LICENSE) &amp; [Third-party notices](THIRD_PARTY_NOTICES.md)

</details>

<p align="center">
  <sub>
    <a href="docs/QUICKSTART.md">Quickstart</a>
    ·
    <a href="docs/TROUBLESHOOTING.md">Troubleshooting</a>
    ·
    <a href="docs/BUILDING.md">Build from source</a>
    ·
    <a href="LICENSE">GNU GPLv3</a>
    ·
    <a href="THIRD_PARTY_NOTICES.md">Third-party notices</a>
  </sub>
</p>
