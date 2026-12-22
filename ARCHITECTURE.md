# TuxDroid Capture (`TuxDroidCapture`) — Program Architecture Document

| Property | Specification |
| --- | --- |
| **Application** | **TuxDroid Capture** |
| **Repository** | `TuxDroidCapture` (separate GNU/Linux-native repository) |
| **Predecessor / Reference** | `wellivea1/WinDroidCapture` (`v0.3.0-dev.3`) |
| **Target OS / Display** | GNU/Linux (x86_64 & aarch64), Wayland primary + X11 fallback |
| **Core Stack** | C17, embedded CPython and PyGObject for Mixer, Meson + Ninja, GTK 4.16+, GLib/GIO/GDBus, PipeWire (`libpipewire-0.3`), FFmpeg (`libavcodec`/`libavformat`/`libavutil`/`libswresample`), Vulkan / OpenGL-EGL + VA-API, Avahi (`avahi-client`), managed `scrcpy` exporter + owned Android server extension |
| **Virtual Outputs** | Primary: **PipeWire** (`Video/Source` + `Audio/Source`, unprivileged userspace, MemFd baseline + optional DMA-BUF) · Optional compatibility: **`v4l2loopback`** |
| **UI/UX Specification** | [docs/UI_SPEC.md](docs/UI_SPEC.md) (authored by GPT-6.3-Astra `xhigh`) |
| **Implementation Split** | [IMPLEMENTATION_SPLIT.md](IMPLEMENTATION_SPLIT.md) (aptitude-based Agent A / Agent B ownership & frozen header contracts) |
| **Document Status** | Architecture v1.1 — reconciled with GPT-6.3-Astra (`xhigh`) systems review |

---

## 1. Product Identity, Goals, and Non-Goals

**TuxDroid Capture** turns an explicitly selected Android phone's **camera** (including direct Camera2 physical rear lenses on supported devices like the Pixel 10 Pro XL) or **display**, plus its **microphone**, into native GNU/Linux virtual camera and virtual microphone inputs—with an integrated, hideable live preview and zero OBS, virtual audio cable, root privilege, or kernel-driver signing requirements in normal operation.

### Primary Goals
1. **First-class PipeWire A/V in unprivileged userspace:** Publish `TuxDroid Camera` (`Video/Source`) and `TuxDroid Microphone` (`Audio/Source`) into the user's PipeWire session—starting with an interoperable **`SPA_DATA_MemFd`** video baseline and adding verified **`SPA_DATA_DmaBuf`** zero-copy as an opt-in/negotiated upgrade. External receiving app compatibility (Discord, Firefox, Chromium, OBS) is **measured and documented per app/version/packaging**, never assumed from node registration alone.
2. **Optional `v4l2loopback` video compatibility:** Provide an explicitly enabled, fault-isolated `/dev/videoN` sink for V4L2-only apps without disturbing PipeWire outputs when absent, busy, or failing.
3. **Phased GPU composition with verified fallback ladder:** Progress cleanly from **CPU reference composition → VA-API + Vulkan → OpenGL/EGL fallback → Vulkan Video**, preserving all 4 live scaling filters (EWA Lanczos sharp, Lanczos 3, Bilinear, Nearest), live rotate/mirror/zoom/pan, and honest Diagnostics reporting of the active transport/sync path.
4. **Effortless, robust device & wireless connection:** Continuous background Avahi + ADB mDNS discovery, strict correlated single-row nearby phones (refusing ambiguous guesses), one-click **Connect**, inline six-digit **Pair & Connect**, and **Pair with QR**—eliminating `WinDroidCapture`'s `"Fill field"` flow while keeping every safety invariant intact.
5. **Preserve `WinDroidCapture`'s engineering discipline:** Explicit selection, zero auto-start, shared ADB compatibility checks, honest layered evidence boundaries, opt-in numeric timing traces, and allowlisted redacted diagnostics.

### Explicit Non-Goals
- No remote touch/keyboard control of the phone, clipboard bridge, or phone app-audio capture in v1.
- No desktop-capture fallback, X11 child-window embedding, or OBS/PulseAudio loopback-cable hacks.
- No silent `sudo`, `pkexec`, `modprobe`, or `adb kill-server` invocation.
- No automatic capture on app launch or device plug-in.
- Capture requires no account. The optional agent adapter can pass authorized samples to a hosted model through its client. See [Agent access](docs/MIXER.md#agent-access).

---

## 2. Lessons Preserved from `WinDroidCapture` & New GNU/Linux Lessons

### 2.1 Lessons Preserved from `WinDroidCapture` (`v0.3.0-dev.3`)

| Lesson from `WinDroidCapture` | How `TuxDroid Capture` Preserves & Improves It |
| --- | --- |
| **Explicit selection & zero auto-start** | Capture starts only on explicit **Start capture**; per-device Camera & Screen profiles persist independently. |
| **Shared ADB hygiene** | Inspect loopback `127.0.0.1:5037` (`host:version`) before ADB CLI actions; never run `adb kill-server` automatically; pass the validated `ADB` binary consistently to all owned children (including `scrcpy-tdc`). |
| **Event-driven ADB tracking + USB/Wi-Fi separation** | Maintain a dedicated `host:track-devices-l` watcher; never conflate USB and Wi-Fi transports of the same phone; rebind transport IDs only when verified identity + transport type match uniquely (and invalidate transport capability cache on rebind). |
| **Direct Camera2 physical-lens access** | Reuse the Apache-2.0 Camera2 extension (`OutputConfiguration.setPhysicalCameraId`, `tdc-physical:<parent>:<member>`) with metadata-driven focal/sensor labeling (`device_profile.c`) and Camera2 `TotalCaptureResult.getPhysicalCameraResults()` member confirmation—never hardcoding IDs or silently falling back to a logical camera. |
| **Session-scoped remote server JAR** | Patch both `push_server()` and `CLASSPATH` in `scrcpy-tdc` to `/data/local/tmp/tuxdroid-scrcpy-<scid>.jar`, preserving stock `/data/local/tmp/scrcpy-server.jar` and concurrent sessions. |
| **Static-screen liveness split from content freshness** | Export ordered heartbeats separately from video packets; keep unchanged screens **Live** while transport/process health holds (distinguishing exporter responsiveness from fresh Android content via exposed content age), while camera mode retains a strict freshness deadline and separate first-frame startup timeout. |
| **Video epochs & keyframe resync on rotation/resize** | Export initial session metadata and `push_session` updates; advance `video_epoch`, flush decoder, drop stale-epoch frames, emit neutral reconfiguring slate until a matching keyframe decodes, and never drop dependent inter-frames blindly. |
| **Shared PTS-aware pacing queue (`Smooth`, `Balanced`, `Minimum`)** | Keep the bounded 1-frame PTS→monotonic-clock pacing stage ahead of preview and outputs—using a **stable anchor + slowly adapted `target_playout_delay`** (fixing Windows's pre-decode margin starvation without injecting per-frame decode jitter). |
| **Independent preview/output lifecycles & immediate Stop privacy** | Preview hiding, tab switches, and minimizing suspend only preview work; Stop synchronously invalidates publication eligibility (`session_generation`) and swaps to black placeholder + neutral slate + audio silence *before* async teardown. |
| **Independent GPU scaling filters** | Retain EWA Lanczos sharp (mpv-derived Jinc LUT + 70% ringing clamp, audited for attribution), separable Lanczos 3, Bilinear, and Nearest—with **strictly independent** Preview vs. Output scaler settings. |
| **Honest verification & opt-in numeric traces** | Keep `AV_CODEC_FLAG_COPY_OPAQUE` correlation, opt-in buffered CSV traces compatible with `plot-timing.py`, and separate synthetic / component / local-receiver / external-app evidence tiers. |

### 2.2 New GNU/Linux Architectural Upgrades & Lessons

| Windows Constraint Eliminated | GNU/Linux Solution in `TuxDroid Capture` |
| --- | --- |
| Unsigned WDM PortCls/WaveRT kernel mic driver blocked on EV signing & HLK | Unprivileged userspace **PipeWire `Audio/Source`** (`libpipewire-0.3`)—validated against WirePlumber & `pipewire-pulse`, with mute/validity/freshness gating at the **final PipeWire RT `on_process` boundary** (zero 120 ms tail leak). |
| Session-0 FrameServer COM DLL + cross-session Named Pipe / `ProgramData` `.shm` pull-RPC + UAC installer | Unprivileged userspace **PipeWire `Video/Source`** (`PW_DIRECTION_OUTPUT`, MemFd baseline + optional DMA-BUF with explicit sync) + optional push-model `v4l2loopback`; zero disk pixel backing. |
| 3-process CPU BGRA `AwmFrameHub` readback & ~310 MB static 4K allocations | **2-process runtime** (`tuxdroid-capture` + managed `scrcpy-tdc` exporter) with a **single dedicated GPU submission thread**, dynamic resolution-sized buffer pools, and refcounted immutable frame handles. |
| Brittle MSVC `dumpbin`/`lib` + `wchar_t` everywhere | **Meson + Ninja** as sole build system using standard `pkg-config`, UTF-8 everywhere (`char *`), and 3 explicit Android server modes (`prebuilt` / `build` / `disabled`) so offline distro builds need neither Java nor Android SDK. |
| Raw C-struct DPAPI persistence (`offsetof` + `wchar_t`) | Versioned **TOML** under `$XDG_CONFIG_HOME/tuxdroid-capture/config.toml` cleanly split into pure `config_schema.c` (validation/migration) + POSIX `config_store.c` (atomic write/backup); zero persisted secrets. |
| Coarse `view->busy` lock, truncated notice, `"Fill field"` wireless UX | Main-context-owned domain state store with **composite revision dependency tuples**, bottom operation bar, Avahi (`avahi-client`) + ADB mDNS strict correlation, one-click Connect, inline 6-digit Pair & Connect, and **Pair with QR**. |

---

## 3. System Architecture & Process Topology

### 3.1 Process & Thread Ownership Topology

```mermaid
flowchart TB
    subgraph Android["Selected Android Device (USB or Wi-Fi ADB)"]
        CAM["Camera2 (Logical or Direct Physical Member)"]
        SCR["Phone Display"]
        MIC["Phone Microphone (Explicit Mic Source)"]
        SRV["scrcpy-server-tdc (Pinned scrcpy + TdcPhysicalCameras.java)"]
        CAM --> SRV
        SCR --> SRV
        MIC --> SRV
    end

    subgraph Child["Managed Child Process: scrcpy-tdc"]
        CLI["Patched scrcpy CLI/Options + Server Push (Session JAR)"]
        SINK["Serialized Export Writer (Protocol v4 over --export-fd)"]
        CLI --> SINK
    end

    subgraph Main["Main Process: tuxdroid-capture (C17 + GTK4)"]
        CTRL["Main Context: Controller Reducer & Authoritative State Store + GTK4 UI"]
        DEV["Async Workers: ADB Guard / track-devices-l / Avahi / Pairing Executor"]
        READ["Socket Reader Thread (Single Reader)"]
        DEC["Video Decode Thread (FFmpeg CPU -> VA-API / Vulkan Video)"]
        PACE["Pacing Thread (CLOCK_MONOTONIC + absolute timerfd)"]
        GPU["Single GPU Submission Owner Thread (CPU Ref -> Vulkan -> EGL)"]
        MBX["Latest-Frame Preview Mailbox (Immutable Refcounted TdcPreviewFrame)"]
        AUD["Audio Ingest Thread (Swr + Drift Comp + Pre-Mute Peak Meter)"]
        RING["Phone PCM ring"]
        EXT["Verified PipeWire input rings"]
        MIX["Native mixer and limiter"]
        DELAY["Video delay queue"]
        PWCTL["PipeWire Control Thread (Registration, Format/Modifier Negotiation, Reconnect)"]
        PWRT["PipeWire RT Thread (Video/Source + Audio/Source Final Mute/Validity Gate)"]
        V4L["Optional V4L2 Worker (/dev/videoN, Non-Blocking Latest-Frame)"]

        READ -- "Video Packets" --> DEC --> PACE --> GPU
        GPU -- "Preview Scaler" --> MBX --> CTRL
        GPU -- "Composed output" --> DELAY --> PWRT
        DELAY -. "Optional output" .-> V4L
        READ -- "Raw PCM" --> AUD --> RING --> MIX --> PWRT
        EXT --> MIX
        CTRL -- "Scene settings" --> MIX
        AUD -- "20-30 Hz Atomic Peak" --> CTRL
        DEV <--> CTRL
        PWCTL <--> CTRL
    end

    SRV -- "ADB Tunnel" --> CLI
    SINK -- "AF_UNIX socketpair (SOCK_CLOEXEC -> dup2)" --> READ
    PWRT --> RECV["Receiving Apps (Discord, Firefox, Chromium, OBS, Local Receiver Test)"]
    V4L -. "V4L2-Only Apps" .-> RECV
    PWRT --> OBS["Independent local receiver"]
    OBS -. "Authorized samples" .-> AGENT["MCP adapter"]
    AGENT -. "D-Bus requests" .-> CTRL
```

**Why this two-process split + single GPU owner?**
1. **Crash & license isolation:** Upstream `scrcpy` teardown/fatal exits stay isolated in `scrcpy-tdc` without tearing down the GTK UI or registered PipeWire nodes, and only compressed packets + raw PCM cross the `AF_UNIX` socketpair.
2. **Unambiguous GPU ownership:** A single dedicated GPU submission thread owns Vulkan queue submission / EGL context currentness and deferred resource retirement—neither GTK4's main thread nor PipeWire's RT thread ever blocks on GPU completion or shares mutable GPU context state.
3. **Realistic process lifetime handling:** Child processes are launched from a dedicated stable launcher context with `SOCK_CLOEXEC` (explicitly remapping only `--export-fd` in the child, never letting ADB descendants inherit it), dedicated process groups, `pidfd_open()` where supported, `PR_SET_PDEATHSIG(SIGTERM)` plus immediate `getppid()` race check in the child, and bounded `SIGTERM` → `SIGKILL` reaping. (Because `PR_SET_PDEATHSIG` tracks the creating thread and cannot guard every kernel edge case, we never claim *absolute* orphan immunity—process groups and explicit reaping remain mandatory.)

### 3.2 Managed `scrcpy-tdc` Patch Boundary & Export Protocol v4

#### Required `scrcpy` Patch Scope
Upstream `scrcpy`'s `app/src/cli.c` disables both video and audio streams when `--no-window`/`--no-playback` are set without an ordinary recording or V4L2 sink. Therefore `scrcpy-tdc` maintains a small, reviewed, version-pinned patch series (applied cleanly at build time; build fails immediately if patch anchors drift):
1. **`cli.c` / `options.h` / `scrcpy.c`:** Recognize and validate `--export-fd=<N>`, count export as an active packet sink during option normalization, attach the export video/audio packet sinks directly to the enabled demuxers, and enforce `--no-control --no-window --no-playback --no-clipboard-autosync`.
2. **`entry.c`:** Guard rail refusing capture without `--no-window`, `--no-playback`, and a valid `--export-fd=<N>` (permitting only read-only query flags otherwise).
3. **`recorder.c` (replaced by `scrcpy-adapter/export_sink.c`):** Single serialized writer guarded by one mutex; exports initial session metadata, `push_session` dimension/resize events, compressed video packets, raw PCM packets, and conditional 250 ms idle heartbeats.
4. **`server.c`:** Session-unique `/data/local/tmp/tuxdroid-scrcpy-%08x.jar` in both `push_server()` and `CLASSPATH` construction, and `SOCK_CLOEXEC` verification so spawned `adb` commands never inherit the export socket.

#### Export Protocol v4 Wire Contract (`include/tdc/protocol.h`)
- **Transport:** Anonymous `socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0)`.
- **Serialization:** Explicit fixed-offset little-endian encoding (`TDC_PACKET_HEADER_BYTES = 56`, zero struct-padding assumptions, zero raw FFmpeg enum ABI values):
  - `magic` (`0x34434454u`), `version` (`4`), `type` (`OPEN=1`, `PACKET=2`, `CLOSE=3`, `DISABLED=4`, `HEARTBEAT=5`, `SESSION=6`), `stream` (`VIDEO=0`, `AUDIO=1`), `codec` (canonical `TdcWireCodec`: `H264`, `H265`, `AV1`, `PCM_S16LE`), `width`, `height`, `sample_rate`, `channels`, `flags` (`CONFIG`, `KEYFRAME`, `CLIENT_RESIZED`), `size` (`<= 16 MiB`), `sequence` (wrapping `uint32_t`, validated as `(uint32_t)(prev + 1)`), `pts_us` (`int64_t`).
- **Robust I/O:** Loop handling partial `writev()` / `read()`, `EINTR`, `EAGAIN`, `EOF`, `SIGPIPE` (`MSG_NOSIGNAL`), strict header validation before allocating payload buffers, bounded backpressure with cancellation wakeup.
- **Audio head-of-line mitigation:** Measure large-keyframe vs. PCM delay under load; protocol v4 reserves an optional dual-socketpair (`--export-audio-fd`) revision if 4K I-frames ever induce measurable audio jitter.

---

## 4. Android Transport, Discovery, and Pairing Architecture

### 4.1 ADB Compatibility & Device Tracking (`src/device/adb_client.c`)
- **Centralized ADB launcher:** Every ADB invocation (including `scrcpy-tdc`'s `ADB` env var) routes through one validated binary, sanitizes conflicting `ADB_TRACE`/`ADB_SERVER_SOCKET`/`ANDROID_ADB_SERVER_PORT` overrides, and verifies loopback `127.0.0.1:5037` (`host:version`) beforehand.
  - *Acknowledged race:* An external user can still start a mismatched ADB server between preflight and CLI execution; if a mismatch is detected before or after an operation, enter `ADB_CONFLICT` cleanly without ever issuing `adb kill-server`.
- **Event-driven tracker:** Dedicated thread reading `0014host:track-devices-l` emits immutable `TdcEvent` transport snapshots to the controller.
- **Linux USB permission guidance:** Explicitly classifies `no permissions` (missing `android-udev-rules` / group membership) separately from `unauthorized` and `offline`.

### 4.2 Wireless Discovery & Strict Correlation (`mdns_provider.c` + `nearby_correlator.c`)
- **Split responsibilities:**
  - **Agent A (`mdns_provider.c`):** Native **`avahi-client`** with GLib main-loop integration (or `org.freedesktop.Avahi.Server.ServiceBrowserNew` / `Server2.ServiceBrowserPrepare`→subscribe→`Start` if using GDBus directly), falling back to `adb mdns services` (~5 s interval, ~1 s during active pairing). Preserves service instance name, type (`_adb-tls-connect._tcp` / `_adb-tls-pairing._tcp`), SRV target, address family, IP, IPv6 scope/interface index, port, and removal events.
  - **Agent B (`nearby_correlator.c`):** Pure deterministic correlator producing unified `NearbyPhone` rows using strict priority (verified known device → unique service instance identity → unique `(srv_target, ifindex)` → unique same-host `(ip, ifindex)` within TTL). **Never guesses** among multiple plausible connect endpoints—surfaces an explicit `Choose connection endpoint` choice.

### 4.3 Pairing Flows (`pair_executor.c` + `pair_flow.c` + `qr_gen.c`)
- **Inline 6-digit Pair & Connect:** Feeds the 6-digit code over a closed-end stdin pipe to `adb pair <ip>:<pair_port>` (never in `argv` or env; `ADB_TRACE` stripped), scrubs memory with `explicit_bzero()`, parses `adb pair`'s output (including returned device GUID when present), checks whether ADB's built-in wireless auto-connect already brought the transport online before issuing an explicit `adb connect` to the correlated connect port, and validates `DEV_AUTHORIZED`.
- **Pair with QR:** Generates `WIFI:T:ADB;S:studio-<10-char-alnum>;P:<16-char-alnum>;;` via `getrandom(2)`, renders locally via `qrcodegen.c` (MIT, crisp integer-scaled black-on-white `GdkTexture`, 120 s TTL), watches specifically for `_adb-tls-pairing._tcp` matching `studio-<10-char-alnum>`, completes pairing via stdin pipe, immediately destroys the QR texture + scrubs secrets, and chains connection/authorization cleanly.

### 4.4 Android Server Extension (`android-server/`)
- Ported from `WinDroidCapture`'s `AwmPhysicalCameras.java` → `TdcPhysicalCameras.java` (Apache-2.0) + `prepare-camera-server.py` + `build-camera-server.sh`.
- **Three explicit Meson server modes (`-Dandroid_server=prebuilt|build|disabled`):**
  - `prebuilt`: Installs a version-pinned, SHA256-verified `scrcpy-server-tdc` DEX + JSON manifest—**zero Java or Android SDK needed for distro or offline builds**.
  - `build`: Compiles from pinned upstream `scrcpy` source + patch series using OpenJDK + Android SDK build-tools and emits the manifest.
  - `disabled`: Builds the app and simulated/PipeWire tests cleanly with phone capture marked unavailable.
- **Version & physical-camera verification:** Validates exact matching upstream client/server pair + TDC protocol version + artifact SHA256. Confirms physical lens binding via `TotalCaptureResult.getPhysicalCameraResults().get(physicalCameraId)` (not focal length alone).

---

## 5. Video Pipeline: Decode, Shared Pacing, GPU Composition & A/V Clocking

### 5.1 Decode & Hardware Interop (`src/media/decoder.c`)
- FFmpeg `libavcodec` with `AV_CODEC_FLAG_LOW_DELAY | AV_CODEC_FLAG_COPY_OPAQUE`, `FF_THREAD_SLICE`, `thread_count = 4`, propagating packet arrival (`CLOCK_MONOTONIC`), decode start, and source PTS gap via `AVBufferRef` opaque metadata.
- **Phased decode/transfer ladder (with explicit format & fallback handling):**
  1. **CPU software decode baseline** (`NV12`, `YUV420P`, `YUVJ420P`)—proves full correctness first.
  2. **VA-API (`AV_HWDEVICE_TYPE_VAAPI`)** → **`av_hwframe_map()`** to `AV_PIX_FMT_DRM_PRIME` (`AVDRMFrameDescriptor` DMA-BUF FDs + modifiers), keeping the underlying `AVFrame` refcounted until GPU composition completes; automatic fallback to `av_hwframe_transfer_data()` or CPU decode on surface exhaustion, unsupported `P010`/10-bit format, or driver failure (reported explicitly in Diagnostics).
  3. **Vulkan Video (`AV_HWDEVICE_TYPE_VULKAN`)** as a later optimization once VA-API + Vulkan composition is proven.
- Rejects unsupported pixel formats explicitly rather than producing corrupted colors silently.

### 5.2 Shared Presentation Pacing & Shared A/V Clock (`src/media/video_queue.c`)
- **Stable clock mapping (fixing per-frame decode-jitter injection):**
  ```text
  deadline(i) = host_anchor
              + (source_pts(i) - source_pts_anchor)
              + target_playout_delay
              + bounded_clock_correction
  ```
  - Initialized from the first valid decoded frame's readiness time; `target_playout_delay` starts at 18 ms (Smooth), 8 ms (Balanced) or `0` (Minimum). In Smooth mode it covers the slowest transit + decode + composition time that recurs within the last 640 frames (about 10 s at 60 fps), plus 1.5 ms, because a frame that is not finished by its deadline is a visible hitch. A single stall in that window is caught up with instead of being buffered for. The delay grows with a late frame, or by at most 3% of a period per frame, and shrinks by at most 0.8%. It stays below 65 ms unless longer bursts keep recurring, and never exceeds ten frames or 320 ms, because the decoded queue has to hold every frame that waits.
  - Balanced mode covers 95% of the last 128 frames plus 0.5 ms, limited to half a period beyond the median frame. It lets rarer slow frames be late and keeps at most three decoded frames waiting.
  - Uses **absolute** `CLOCK_MONOTONIC` deadlines via `timerfd_create(..., TFD_CLOEXEC | TFD_NONBLOCK)` + `TIMER_ABSTIME` + `eventfd` cancellation in `poll(2)`.
  - Distinguishes **first-frame startup timeout** (15 s), **camera freshness timeout**, **variable-rate static screen pauses** (re-anchoring only on verified pause/discontinuity, not blindly resetting on every 250 ms screen pause), **bounded decoded-frame dropping under overload** (depth 2), and **compressed-stream decoder keyframe resync**.
- **Shared A/V clock alignment (`src/media/av_clock.c`):**
  - Preserves Android audio & video `pts_us` on their shared capture timebase, validates timestamp sanity, and combines `pw_stream_get_time_n()` (PipeWire graph delay/rate) + video playout delay + resampler delay to measure initial A/V offset and sustained drift independently.
  - Explicitly initializes `libswresample` for continuous equal-rate micro-compensation (`swr_set_compensation` with `SwrContext` configured so compensation never triggers resampler reinitialization), correcting only sustained drift beyond deadband.
  - Lining audio up with video never drains the microphone buffer. The RT callback records how much audio would be left if the read came just before the next phone block, because the two clocks drift past each other. The correction keeps at least 3 ms of it over the last 5 s or so. With low video delay, audio can therefore play slightly after the picture instead of breaking up.
  - The resampler corrects at most 500 ppm, so audio that is 30 ms late or more is skipped in one step, with a 5 ms crossfade. What piled up while the receiver froze goes about a second later. Any other surplus may be protecting against uneven arrival, so it goes only after a minute in which no read needed it.

### 5.3 GPU Composition, Shaders & DMA-BUF Synchronization (`src/render/`)
- **Single GPU submission owner thread** drives `TdcRenderer`:
  - **Camera first:** the virtual camera picture is finished and read back in its own batch. The preview is queued after it, and is handed to GTK once its fence has signaled, so it never misses a refresh waiting for the GPU. Pictures shown at native size skip the scaling filter.
  - **Phased backends:** (1) Reference CPU composer (Phase 6 baseline) → (2) **Vulkan** with build-time SPIR-V shaders (`glslc`/`glslangValidator`) + `VK_EXT_external_memory_dma_buf` + `VK_EXT_image_drm_format_modifier` (Phase 7) → (3) **OpenGL ES 3.0 / OpenGL 3.3 + EGL** DMA-BUF fallback (Phase 7).
  - **4 live scaling filters** (independent Preview & Output instances): EWA Lanczos sharp (2048-entry `R32F` Jinc LUT + 70% ringing limiter, >3.5× downscale or software fallback to Lanczos 3), separable Lanczos 3 (`RGBA16F` intermediate), Bilinear, Nearest—validated against reference golden images for chroma alignment, BT.601/709 limited/full range, rotation, mirroring, and Fit/Fill/Zoom/Pan.
  - **Mandatory DMA-BUF synchronization contract:**
    1. **PipeWire explicit sync (feature-gated at build & runtime):** Negotiate `SPA_META_SyncTimeline` acquire/release timeline points; recycle GPU buffers only after consumer release timeline fires.
    2. **Implicit DMA-BUF sync:** Use **`DMA_BUF_IOCTL_EXPORT_SYNC_FILE`** / **`DMA_BUF_IOCTL_IMPORT_SYNC_FILE`** to bridge Vulkan/EGL explicit fences with kernel `dma_resv` fences; never confuse `DMA_BUF_IOCTL_SYNC` (CPU cache coherency only) with GPU execution sync.
    3. **MemFd baseline:** Wait for GPU readback completion on the GPU owner thread before marking the CPU-visible MemFd buffer ready for PipeWire RT dequeue.

---

## 6. Output Subsystems (PipeWire Primary + Optional `v4l2loopback`)

### 6.1 PipeWire Virtual Camera (`src/output/pw_camera.c`)
- **Direction & properties:** `PW_DIRECTION_OUTPUT` with:
  - `node.name = "tuxdroid.camera"`, `node.description = "TuxDroid Camera"`
  - `media.type = "Video"`, `media.role = "Camera"`, `media.class = "Video/Source"`, `node.virtual = "true"` (no undocumented `media.category=Source`).
- **Control vs. RT separation:**
  - `pw_thread_loop` control thread owns node registration, WirePlumber/PipeWire daemon reconnect recovery (recreating nodes and invalidating cached node IDs), format/modifier negotiation, and buffer pool allocation.
  - RT `on_process` callback performs **only** bounded buffer dequeue, pointer/memfd/fd handoff, metadata timestamps, and enqueue—never GPU work, allocations, Cairo rendering, or blocking locks.
  - Respects `pw_stream_is_driving()` / `pw_stream_trigger_process()` when driving vs. graph-driven processing (no competing independent frame clocks).
- **Interoperability-first negotiation (MemFd baseline → optional DMA-BUF):**
  - Advertises **`SPA_DATA_MemFd`** formats first for maximum compatibility across Firefox, Chromium/WebRTC, Discord, and OBS (`NV12`, `I420`, `BGRA`; `720p30` & `1080p30` initially, then `1080p60` & `4K30`; `YUY2` if external-app testing shows need), because upstream WebRTC PipeWire capture maps via the first data descriptor and can fail on tiled/multi-object DMA-BUFs.
  - Negotiates `SPA_DATA_DmaBuf` only when the consumer explicitly negotiates compatible DRM format + modifier + sync capabilities, following full 7-step SPA fixation, plane/offset/stride validation, and safe fallback renegotiation on error.
- **Persistent lifecycle & privacy:**
  - Registered while app is open. Idle (`PW_STREAM_STATE_PAUSED`) suspends output composition. Streaming while stopped delivers a pre-rendered cached neutral slate (Cairo/Pango rendered off the RT thread); streaming a static screen repeats the latest valid frame at negotiated cadence.
  - Privacy guarantee applies strictly to all newly published buffers after synchronous Stop invalidation (previously delivered buffers remain owned by external consumers).

### 6.2 PipeWire Virtual Microphone (`src/output/pw_mic.c`)
- **Direction & properties:** `PW_DIRECTION_OUTPUT` with:
  - `node.name = "tuxdroid.microphone"`, `node.description = "TuxDroid Microphone"`
  - `media.type = "Audio"`, `media.role = "Communication"`, `media.class = "Audio/Source"`, `node.virtual = "true"` (verified against WirePlumber & `pipewire-pulse`; `Audio/Source/Virtual` tested as alternative during Phase 2 feasibility—publish one node only, never alter system default source).
- **Per-input mixing.** The Android audio pipeline feeds a stereo PCM ring. Two additional rings accept verified local sources. The real-time callback in `src/output/mixer.c` reads a consistent control snapshot, checks each source independently, applies delays and gain, sums in floating point, limits the peak and publishes stereo S16_LE. Phone mic availability does not gate the other channels.
- **Mute and Stop.** The final publication check blocks output after Stop or master mute. A generation change flushes pending samples and invalidates delay history. No Python runs in the real-time callback.

### 6.3 Camera delay and V4L2 compatibility

`src/media/video_delay.h` buffers composed output on the render thread, before publication to PipeWire or V4L2. The framing preview retains its own timing. The queue drops history on format, epoch or delay changes. A 256 MiB limit bounds memory use, with frame repetition possible at high resolutions.

- Validates `device_caps`, re-validates the device after `open(O_WRONLY | O_NONBLOCK)`, checks actual returned `VIDIOC_S_FMT` dimensions/format/stride/`sizeimage`, tests `exclusive_caps=1` enumeration before/after opening producer, publishes neutral slate frames on Stop, and treats suggested `video_nr` in the copyable `modprobe` command as advisory.

### 6.4 Mixer control and optional observation

`src/agent/host.c` embeds CPython and connects the GTK Mixer page to native controls. The session bus service `io.github.wellivea1.TuxDroidCapture.Mixer` exposes scene commands, observation requests and one-time media retrieval. `tdcctl` uses the scene interface. The separate stdio MCP adapter runs only when launched by its host.

`src/receiver_test/pw_receiver.c` verifies negotiated outputs independently of the preview. `capture.py` checks link identity, observes a common interval and reports timing discontinuities. `signals.py` compares audio transients with visible changes. The controller validates permissions and the active session and mix revision before returning a sealed file descriptor. Corrections require a separate grant and fresh measurements. See the [mixer guide](docs/MIXER.md) for the permission lifecycle, timing limits and private-graph tests.

---

## 7. State Management, Settings Semantics & UI Integration

### 7.1 Six Independent Internal State Machines (`include/tdc/state.h`)
All authoritative state lives on the **main context** (updated exclusively via immutable `TdcEvent` deliveries from workers—workers never mutate `TdcAppState` directly):

| Domain | Internal States |
| --- | --- |
| **Capture session** | `Stopped`, `Probing`, `Ready`, `Starting`, `Live`, `Waiting`, `Reconfiguring`, `Reconnecting`, `Stopping`, `Failed` |
| **PipeWire registration** | `Unavailable`, `Registering`, `Registered`, `Failed` |
| **PipeWire activity** | `Idle`, `Negotiating`, `Streaming` |
| **Video content** | `StoppedSlate`, `ReconfiguringSlate`, `LiveFrame`, `Stale` |
| **Microphone content** | `Off`, `WaitingForPcm`, `Live`, `Muted`, `Stale` |
| **Local receiver test** | `NotRequested`, `Running`, `Passed`, `Failed`, `Inconclusive`, `Canceled` |

UI status labels (`ADB`, `Capture`, `Camera`, `Mic`) derive deterministically from these six internal machines via a single presentation mapper matching [docs/UI_SPEC.md §7.2](docs/UI_SPEC.md).

### 7.2 Composite Revision Dependency Fencing (`include/tdc/revisions.h`)
Every async operation carries and validates an explicit dependency tuple—stale completions are discarded before state mutation:
- **Capability probe:** `(transport_key, transport_incarnation, probe_rev)`
- **Wireless pairing:** `(pair_op_rev, discovery_gen, target_endpoint_id)`
- **Session startup:** `(session_gen, launch_plan_rev)`
- **Preview submission:** `(session_gen, video_epoch, composition_rev, preview_vis_gen)`. A frame with an older `composition_rev` is still shown, so that zooming and panning never blank the preview
- **PipeWire video buffer:** `(session_gen, video_epoch, negotiated_format_gen)`
- **Local receiver result:** `(test_rev, tested_node_id, tested_session_gen)`

**Synchronous Stop rule:** Clicking Stop synchronously increments `session_gen` & `preview_vis_gen`, flips atomic publication-eligibility flags to `false`, clears the GTK preview mailbox to the opaque black placeholder, and engages the PipeWire RT slate/silence gates *before* async child/GPU teardown runs.

### 7.3 Normative Settings Application & Persistence Matrix (Reconciled with `docs/UI_SPEC.md §5.5`)
Maintain separate **draft → validated requested → pending application → effective** records; older restart completions never overwrite newer drafts:

Persisted settings are written only by **Save settings** (Capture or Settings page) or by **Save** in the prompt that appears when the window closes with unsaved changes. Per-device settings are keyed by the hardware serial. A Wi-Fi phone's serial is read once per connection with `getprop ro.serialno`, because its ADB serial is an address that changes.

| Setting | Application Timing | Persistence (`config.toml`) |
| --- | --- | --- |
| Device / Video source | **Stop required** | Per-device `last_kind`, last selected identity |
| Camera/Display, Profile, Size, FPS, Orientation, Codec, Bitrate, Encoder, Hardware zoom, Audio source (`Off`/`Phone mic`) | **Restart** (coalesced ~400 ms while running) | Per-device `[devices.<id>.camera]` / `[devices.<id>.screen]` |
| Output rotation, Framing, Mirror, Digital zoom & pan | **Live** | Rotation/Framing/Mirror persisted per device; Zoom/Pan session-transient (reset `1.00×` on launch) |
| Preview scaling / Output scaling | **Live, strictly independent** | `[video]` `preview_scaler`, `output_scaler` |
| Mute output | **Live (immediate RT gate)** | Session-scoped: survives source restarts & reconnects; resets to unmuted on explicit Stop→Start and relaunch |
| Hide preview | **Live (preview consumer only)** | Session-transient (Visible on launch) |
| Appearance (`System`/`Light`/`Dark`) | **Live** | `[appearance]` `color_scheme` |
| Preferred output format & Presentation pacing | **Next start** *(kept consistent with `UI_SPEC.md §5.5 & §5.18`)* | `[video]` `preferred_width`, `preferred_height`, `preferred_fps`, `pacing` |
| `v4l2loopback` enable / device | **Next start** (or idle toggle; isolated from PipeWire) | `[outputs]` `v4l2_enabled`, `v4l2_device` |
| Dependency overrides (`adb`, managed `scrcpy`) | **Explicit Apply while idle** | `[dependencies]` `adb_mode`, `adb_path`, `scrcpy_mode`, `scrcpy_path` |
| Auto-select / Select after connect / Bounded reconnect | **Immediate preference** | `[session]` booleans (reconnect defaults `false`) |

Configuration is cleanly split into pure `src/core/config_schema.c` (TOML parsing, bounds, enum spelling, migration) and POSIX `src/platform/config_store.c` (XDG resolution, mode `0600`, `config.toml.v<N>.bak` pre-migration backup, atomic `tmp`→`fsync`→`rename`, refuse to overwrite corrupt/future schema).

### 7.4 GTK4 Preview Widget & Fallback Ladder (`preview_widget.c` + `preview_bridge.c`)
1. Intersect `gdk_display_get_dmabuf_formats()` with GPU renderer capabilities → **`GdkDmabufTextureBuilder`** (zero-copy Wayland/X11; DMA-BUF FDs retained through texture destroy callback and returned to GPU owner thread for deferred retirement).
2. Compatible shared-context **`GtkGLArea`** import fallback.
3. CPU-visible **`GdkMemoryTexture`** fallback (guaranteed working on software/VM/Phase-2 synthetic builds).
- Physical canvas dimensions use fractional **`gdk_surface_get_scale()`** while keeping pointer/wheel/drag gestures in logical coordinates.
- Latest-frame mailbox schedules at most one GTK redraw per frame clock and verifies `TdcPreviewToken` both on enqueue and inside `snapshot()`.

---

## 8. Security, Privacy, Packaging & Repository Layout

- **Credential hygiene:** Ephemeral pairing codes and QR secrets live in a separate transient memory contract, are passed only via stdin pipe, never enter `argv`/env/logs/config/exports, and are scrubbed with `explicit_bzero()`. QR `GdkTexture` is destroyed immediately on pair/cancel/expiry.
- **Allowlisted diagnostics:** Structured allowlist export strips serials, IPs/hostnames, home usernames, and accidental tokens before serialization.
- **Packaging realities:**
  - **Primary:** Native **openSUSE RPM**, Fedora RPM, Debian/Ubuntu DEB, Arch `PKGBUILD`/AUR, and AppImage.
  - **Flatpak (secondary, documented caveats):** PipeWire node access works via PipeWire socket permissions, **not** `org.freedesktop.portal.Camera` (which is for camera *consumption*, not virtual camera *publication*); USB ADB (`--device=all`), host ADB `127.0.0.1:5037`, and Avahi D-Bus require explicit sandbox permissions.
- **Shared Contract Headers (`include/tdc/`):** 15 frozen C17 headers with strict single-owner governance (full ownership & directory map in [IMPLEMENTATION_SPLIT.md](IMPLEMENTATION_SPLIT.md)), keeping GTK, FFmpeg, Vulkan, and PipeWire types completely out of domain headers.

---

## 9. Revised 10-Phase Implementation & Qualification Roadmap

> **Key architectural milestone:** **Phase 2 delivers a working synthetic PipeWire camera + microphone controlled from the real GTK4 shell and verified by an independent local receiver** (proving slate, silence, frame delivery, and mute behavior) *before* investing in scrcpy patching, Camera2 extensions, or DMA-BUF GPU interop.

| Phase | Core Deliverable | Hard Exit Gate |
| --- | --- | --- |
| **1. Contracts & scaffold** | Frozen `include/tdc/` headers, Meson build, dependency probes, fake backend, controller reducer, GTK4 4-page shell, TOML schema | Independent compilation of Agent A & B targets against frozen contracts; `-Wall -Wextra -Werror` + ASan/UBSan pass. |
| **2. Early PipeWire feasibility** | Real synthetic `SPA_DATA_MemFd` `Video/Source` + 48 kHz `Audio/Source` + minimal local receiver wired to GTK4 shell | Real PipeWire & `pipewire-pulse` enumeration, stopped slate, live synthetic frames, RT mute silence gate, browser smoke test. |
| **3. Device inventory & ADB** | ADB compatibility guard, `host:track-devices-l`, USB permission guidance, parsers, selection, capability state, Capture device chooser | Conflict block (no `kill-server`), unauthorized/offline/USB-vs-Wi-Fi tests, zero auto-start verified. |
| **4. Unified wireless & QR** | `avahi-client` + ADB mDNS fallback, strict correlator, inline 6-digit Pair & Connect, QR pairing (`studio-` + `qrcodegen`), manual fallback | Physical QR & 6-digit pairing, ambiguity picker, cancellation safety, zero credential leaks verified. |
| **5. Managed `scrcpy-tdc` & server** | Pinned upstream scrcpy + full CLI/sink/JAR patch series, protocol v4 over `--export-fd`, `scrcpy-server-tdc` (`prebuilt`/`build`/`disabled` modes) | Real phone camera (including Pixel physical lenses) & screen packets + raw PCM + `push_session` epochs; stock `scrcpy` untouched. |
| **6. Reference CPU media pipeline** | FFmpeg CPU decode, stable-anchor `timerfd` pacing queue, lock-free audio ring + drift comp, CPU reference composition, full Capture inspector & mailbox | End-to-end real Android camera/screen/mic capture to PipeWire receiver + live rotate/mirror/zoom/pan/mute. |
| **7. GPU acceleration & DMA-BUF** | VA-API (`av_hwframe_map`), Vulkan + SPIR-V 4 scalers + color/NV12 shaders, EGL fallback, explicit/implicit DMA-BUF sync, `GdkDmabufTextureBuilder` | Golden shader parity across all 4 scalers & color ranges, verified fallback ladder, zero stale frames on Stop/Hide/rotate races. |
| **8. V4L2 & fault resilience** | Optional `v4l2loopback` worker + `modprobe` helper, PipeWire/WirePlumber daemon restart recovery, bounded opt-in reconnect, GPU failure recovery | Fault injection proves isolated V4L2 failure, PipeWire restart recovery, and preserved mute across reconnects. |
| **9. Diagnostics & timing** | Full local receiver test UI, expandable stage telemetry, batched incremental log, allowlisted redacted export, `plot-timing.py` CSV traces | Privacy fixture suite, malformed/truncated protocol fuzzing, stage-latency & cadence graphs verified. |
| **10. Release qualification** | OpenSUSE RPM/packaging, offline `prebuilt` build without Java/SDK, TSan/ASan/UBSan, 30-min A/V clap-sync & drift, Wayland/X11 mixed-DPI matrix | External app matrix (Firefox, Chromium, Discord, OBS by version/backend), all 20 release-blocking UI invariants (`INV-01`–`INV-20`) pass. |
