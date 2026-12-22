# Mixer and agent monitoring

Open **Mixer** with **Ctrl+5**. Each scene controls which sources feed **TuxDroid Microphone**, their levels and their timing. You can use the mixer without an agent.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="images/app-mixer-dark.png">
  <img src="images/app-mixer-light.png" alt="Custom Voice and piano scene with an 80 ms audio delay and an extra 25 ms on the piano">
</picture>

## Set up a mix

1. In **Capture → Audio → Source**, select **Phone microphone** if you want voice audio. Start capture. If the app marks the change **Restart**, restart capture to apply it.
2. Open **Mixer**. The initial **Default** scene contains only the phone channel. To keep it unchanged, choose **New scene**, enter a name and leave **Copy current mix** checked.
3. Choose **Add input** and select a supported source. Newly added channels start muted in the UI. Click **Unmute**, then set the channel gain. **Mix options** can lower the other inputs when the phone signal crosses the voice threshold.
4. In Discord, OBS or your browser, choose **TuxDroid Microphone** and **TuxDroid Camera**. Selecting the physical piano directly bypasses TuxDroid's mixer.
5. Play or speak at performance volume. An input's meter shows its level whenever the source is connected, even while capture is stopped, nothing is receiving or the channel is muted. A muted channel's meter is grey. The phone needs a running capture. Adjust individual gains before raising the master. The default peak limiter caps the output at −1 dBFS. **Mute all** and **Ctrl+M** gate every input, even when you recall a different scene.
6. Press **Ctrl+S** to save. With Mixer open, use **Alt+1** through **Alt+9** to recall a scene. A dot marks unsaved changes. Switching scenes keeps edits in memory. If you close the app with unsaved scenes, it asks whether to save them. The scene you used last opens at startup.

Use **…** next to **New scene** to rename, duplicate, revert or delete a scene. The app saves scenes in `$XDG_CONFIG_HOME/tuxdroid-capture/scenes.json`, normally under `~/.config`.

### Supported sources

| Input | Command key | How it connects |
|---|---|---|
| Phone microphone | `phone` | Android mic enabled in Capture |
| Roland Digital Piano | `roland` | PipeWire source name beginning with `alsa_input.usb-Roland_Roland_Digital_Piano-` |
| Laptop microphone | `laptop` | PCI audio source with “Digital Microphone” in its description |

External input matching requires exactly one matching device. TuxDroid leaves a missing or ambiguous channel silent and keeps the system defaults unchanged. The piano and the laptop microphone stay open while they are in the current scene, so the meters work and unmuting is immediate. Remove a channel, or use a scene without it, to release the device.

| Status | Meaning |
|---|---|
| **Not connected** | No matching device. The channel connects by itself once the device appears. |
| **Several found** | More than one device matches. Disconnect the others. |
| **Turned off** | The piano is plugged in, but its profile is **Off** in the system's sound settings. |
| **Disconnected** | An unmuted input dropped out during capture. Reconnect it and choose **Refresh routes**. |

**Refresh routes** also turns on a piano that is **Turned off**. It prefers a profile that only records. If the system offers just **Pro Audio**, the piano appears as an output as well. The change is not stored, so the system may turn the piano off again after a replug. See [troubleshooting](TROUBLESHOOTING.md#audio-is-silent-or-choppy) if the signal is missing.

### Manual timing

Delay whichever signal arrives first. **A/V sync** adds 0–2,000 ms to the entire mix or outgoing picture. If only one sound source is early, choose its **… → Input delay** and add 0–500 ms. In the example above, the piano receives 80 ms from the mix plus 25 ms on the channel, for a total of 105 ms.

**Timing details** shows configured delays. It excludes device and network latency. Check the receiving app because the framing preview comes before the video delay. When a scene delays video, a separate output clock follows the camera timestamps. It uses the existing delay to smooth delivery, including in **Minimum latency** mode. A zero video delay bypasses this queue. Changing the video delay clears pending pictures. The queue has a 256 MiB budget, so long delays at high resolutions may reduce the delivered frame rate.

## Connect Astra

On a development build, register the adapter once from the repository root. Use the build directory that contains the running executable.

```sh
codex mcp add tuxdroid -- /usr/bin/python3 -I "$PWD/build/meson/src/agent/adapter.py"
codex mcp get tuxdroid
```

For a system package, use the installed absolute adapter path, usually `/usr/share/tuxdroid-capture/agent/adapter.py`. Start a new Codex session after registration if the tools are missing. Use a client that accepts MCP audio and image results. No API key or upload service is built into the adapter.

1. Ask Astra to call **test_transport** with mode **av**. This needs no running app and uses synthetic media. Verify that the client receives a low, high, low sequence and three numbered images. If the client cannot receive audio, request `audio_delivery=false` for local measurements. The agent should label those as measurements.
2. Ask Astra to call **connect** while the app is running. The app checks the adapter process and launch path before restoring media access. On a new installation all permissions start off.
3. Start capture. In **Mixer → Agent access**, check the client PID and select the permissions to remember. Review the [access controls](#agent-access) before sharing a sample.
4. Try “Observe the mix and camera together for four seconds and tell me whether my key strikes line up.” Ask for **watch** to check levels and dropouts without returning raw media. Use **Stop monitoring** in the action band to revoke access, or **Revoke all** in the menu.

## Agent access

| Permission | What it allows |
|---|---|
| Allow local mixer commands | Programs on your user session bus, including `tdcctl`, can inspect levels, change scenes and adjust timing. This permission also works when the adapter is disconnected. |
| Listen to mixed output | The connected adapter can request audio from the full mix. Master mute blocks delivery. |
| View camera output | The adapter can request images of the outgoing camera or shared screen. Enable listening too for paired observations. |
| Isolated inputs | Grant access to individual channels after gain and mute, without changing what the audience hears. Switching scenes clears these grants. |
| Allow verified sync corrections | The adapter can apply a bounded correction after a successful measurement. Manual mixer commands have their own permission. |

**Session limit** starts unchecked. With it off, granted access has no time limit and the minutes field is disabled. Check it to set a shared 1–60 minute countdown. The countdown begins on the first grant, or immediately if access is already granted. Changing the duration restarts the countdown. Selecting more permissions leaves the existing deadline in place. Uncheck the box to remove the timer without interrupting access.

TuxDroid remembers the checkbox, duration and selected permissions in `$XDG_CONFIG_HOME/tuxdroid-capture/agent-access.json`. The saved permissions are tied to the adapter installation path. Stopping capture or disconnecting the adapter cancels pending media and suspends delivery. Once capture is live and the same adapter reconnects, it can request samples again. Restarting the app does not extend a timed grant. Expiration, **Revoke all** and **Stop monitoring** clear saved permissions while preserving the timer preference.

The agent host may send samples to a hosted model. A grant applies to the adapter installation. Different agent sessions using that installation can use the same saved permissions. The app checks the adapter's D-Bus sender, process and launch path. That does not isolate other programs already able to use the desktop's microphone, camera or PipeWire permissions. Revocation cancels pending work and cannot recall content already delivered.

## Tools and evidence

| Tool | Behavior |
|---|---|
| `test_transport` | Generates local synthetic audio, video frames or both. |
| `connect` | Binds the adapter to the current session bus and reports granted permissions. |
| `mixer` | Reads levels, inspects scenes, applies edits, recalls scenes, performs manual sync changes or activates panic mute. |
| `observe` | Returns 250–5000 ms of authorized media. Use `audio`, `video` or `av`. Audio is stereo PCM WAV. Video returns one to ten ordered PNG frames with time offsets. Use source `mix` or an explicitly authorized isolated audio channel. |
| `watch` | Checks the selected streams locally for 1–60 seconds, using successive bounded windows. Returns measurements at the first detected fault or at the end. Repeat to continue. |
| `correct_sync` | Uses a recent observation ID and a separate adjustment grant. Remeasures after one bounded correction and reverts a regression or inconclusive check. |
| `stop_observing` | Cancels the pending sample and discards unclaimed media. The user can also revoke the permissions themselves. |

Monitoring verifies local PipeWire targets and graph links. It does not verify V4L2 compatibility output, remote Discord playback, network delay or client-side noise suppression. The receiver uses the observed presentation timestamps or the PipeWire graph clock, with additional uncertainty for the audio quantum. It processes motion at the received frame rate on reduced images. The adapter transfers approved media via a single-use sealed memory descriptor that expires after three seconds. No media files are created by monitoring. The local service invalidates pending deliveries on changes to capture, source, scene, mute or authorization. Switching scenes clears isolated grants.

## Sync calibration

Use at least three clearly visible and audible, separated events during a four-second paired sample. A clap or isolated key attacks in a still scene work best. Repeat the pattern during verification. The estimator matches visible motion changes to audio onsets. It cannot identify individual keys or establish causality from background motion. Without enough unambiguous matches, the result is inconclusive.

A positive error means sound is late. A positive nudge delays audio. **Allow verified sync corrections** requires both media grants and local mixer control. A correction requires a fresh measurement within 15 seconds, the same session and scene revision, no detected Discord route mismatch, and an adjustment larger than the uncertainty and no larger than 120 ms. The result stays unsaved. Save only after verification. The separate local mixer permission allows manual timing changes even when measured corrections are disabled.

## Local commands

Enable **Allow local mixer commands**. Packages install `tdcctl`. From a source checkout, substitute `./build/meson/src/agent/scene.py` for `tdcctl`. Both use the same session bus controller as the MCP adapter.

The example below creates a custom scene from the current mix and saves two timing adjustments. Use it with a connected piano after checking the gain. Command-line inputs default to unmuted unless you specify `"muted":true`.

```sh
tdcctl status
tdcctl list
tdcctl create "Live set" --mix '{"inputs":{"roland":{"gain_db":-4}}}' --recall
tdcctl sync --audio 80
tdcctl sync --input roland --audio 25
tdcctl sync --nudge -5
tdcctl sync
tdcctl save
tdcctl recall Default
```

Use `tdcctl panic` to mute the master output immediately.

Use `tdcctl sync --save` to persist just the output timing, preserving other unsaved changes. Use `--input roland --save` for that channel's delay. A saved mix patch uses signed `av_sync_ms`, positive for audio delay and negative for video delay. Manual creation and update can apply and recall a scene together. A null input removes it.

## Verification

```sh
meson compile -C build/meson
meson test -C build/meson mixer-dsp agent-signals --print-errorlogs
scripts/test-agent-monitor.sh build/meson
```

The last command uses temporary Xvfb, PipeWire, WirePlumber and D-Bus sessions with hardware monitors disabled. It needs `pw-cat`, `pw-cli`, `pw-dump`, `dbus-run-session`, Python GTK bindings and the native test executable. It generates tones, moving luminance changes and a 44.1 kHz 24-bit virtual piano. It exercises the real MCP subprocess, permission restoration across three app launches, timer expiry, grant denial, cancellation, scene isolation, media payloads, monitoring and conditional correction. No Android phone is required.

[Back to README](../README.md) · [Controls](CONTROLS.md) · [Troubleshooting](TROUBLESHOOTING.md)
