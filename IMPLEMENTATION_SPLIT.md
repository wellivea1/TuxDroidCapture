# TuxDroid Capture — Aptitude-Based Implementation Split & Contract Governance

This document defines module ownership, frozen C17 header contracts (`include/tdc/`), and parallel execution phases between:

- **Agent A — Gemini Neon (Antigravity):** Owns the **executable integration branch**, OS/systems integration, build/packaging/CI, PipeWire/V4L2/FFmpeg/VA-API/Vulkan/EGL/GLSL media & rendering execution, POSIX IPC/subprocesses, ADB/Avahi OS providers, `scrcpy-tdc` + Android server toolchain, and hardware/integration test harnesses.
- **Agent B — GPT-6.3-Astra (`xhigh`, via Codex CLI):** Owns **application semantics, behavioral state machines, and GTK4 presentation** (having authored [docs/UI_SPEC.md](docs/UI_SPEC.md)): domain types/revisions/state reducer, ADB output parsers, strict wireless correlator, pairing & reconnect state machines, profile/config validation & migration, diagnostics model & redaction policy, all GTK4 widgets/CSS/accessibility/state copy, pure state-machine/schema tests, and independent adversarial review of cancellation, correlation, credentials, and stale-frame invariants.

---

## 1. Frozen Shared Header Contracts (`include/tdc/`)

Each header has **one editing owner**. Interface changes require explicit review by the consuming agent. No GTK, FFmpeg, Vulkan, EGL, Avahi, or PipeWire implementation types may appear inside domain headers.

| Header | Owner | Scope & Contract |
| --- | :---: | --- |
| `include/tdc/types.h` | **B** | Stable IDs, domain enums (all 6 internal state machines), error codes, UTF-8 bounds |
| `include/tdc/revisions.h` | **B** | Composite revision tokens (`TdcSessionToken`, `TdcPreviewToken`, `TdcProbeToken`, `TdcPairToken`, `TdcOutputToken`, `TdcTestToken`) |
| `include/tdc/device.h` | **B** | Connected transport records, raw discovery advertisements, correlated `TdcNearbyPhone`, endpoint IDs |
| `include/tdc/profiles.h` | **B** | Draft / validated / pending / effective Camera & Screen profiles, capabilities, immutable `TdcLaunchPlan` |
| `include/tdc/composition.h` | **B** | Rotation, framing, mirror, zoom/pan, independent preview/output scalers, normalized rect calculation |
| `include/tdc/diagnostics.h` | **B** | Typed diagnostic measurements, explicit `Unknown`/`NotMeasured`/`NotRequested`/`Unavailable` markers, allowlisted export structs |
| `include/tdc/config.h` | **B** | Versioned `TdcConfig` schema (`schema_version = 1`), defaults, bounds, TOML encode/decode/migration API |
| `include/tdc/state.h` | **B** | Immutable `TdcStateSnapshot`, domain revisions, controller dispatch/receive entrypoints, UI presentation mapper |
| `include/tdc/commands.h` | **B** | Typed UI intents & per-setting patch commands (`TdcCommand`) |
| `include/tdc/events.h` | **B** | Typed async backend completions (`TdcEvent`) carrying provenance & revision tokens |
| `include/tdc/backend.h` | **A** | `TdcBackend` vtable (`submit`, `cancel`, `publish_composition`, `set_mute`, `invalidate_session_sync`, `shutdown`) + transient credential ownership |
| `include/tdc/protocol.h` | **A** | Export protocol v4 constants, canonical `TdcWireCodec`, fixed-offset LE header encode/decode (`TDC_PACKET_HEADER_BYTES`) |
| `include/tdc/preview.h` | **A** | Refcounted immutable `TdcPreviewFrame` (`MemFd`/CPU pixels, DMA-BUF planes+modifiers, GL handle), retention & deferred retirement callbacks |
| `include/tdc/outputs.h` | **A** | PipeWire camera/mic node lifecycle, negotiated format descriptors, RT mute/validity gate, optional V4L2 status |
| `include/tdc/config_store.h` | **A** | POSIX/XDG path resolution, async load, atomic `tmp`→`fsync`→`rename` save, pre-migration backup |

### Mandatory Cross-Boundary Threading & Ownership Rules
1. `tdc_backend_submit()` copies submitted requests synchronously before returning.
2. `tdc_controller_receive()` runs **only** on the main context; worker threads never mutate `TdcAppState`.
3. `tdc_backend_invalidate_session_sync()` synchronously bumps eligibility generations and engages RT mute/slate gates before returning—never waiting on subprocess exit or GPU teardown.
4. Transient pairing secrets (`TdcPairingSecret`) are passed by one-shot move handle, never copied into logs/snapshots, and scrubbed with `explicit_bzero()` immediately after handoff to stdin pipe.
5. `TdcPreviewFrame` payloads are immutable from creation through final `tdc_preview_frame_unref()`; GPU/FD retirement executes on the owning backend thread.

---

## 2. Module Ownership Map (Zero File-Level Overlap)

| Directory / Module | Owner | Rationale |
| --- | :---: | --- |
| `meson.build`, `meson_options.txt`, CI, RPM/packaging scripts | **A** | Local toolchain execution, `pkg-config` probes, sanitizer targets |
| `scrcpy-adapter/`, `android-server/` | **A** | Pinned upstream scrcpy C patch series, Java/DEX build, AF_UNIX `--export-fd` |
| `src/platform/` (`process.c`, `config_store.c`, `clock.c`, `rtkit.c`, `secret.c`) | **A** | Linux `pidfd`/`PR_SET_PDEATHSIG`, XDG atomic I/O, `timerfd`, `explicit_bzero` |
| `src/device/` OS providers (`adb_client.c`, `mdns_provider.c`, `pair_executor.c`, `scrcpy_argv.c`) | **A** | Loopback 5037 socket, `avahi-client` GLib loop, stdin-pipe `adb pair`, argv construction |
| `src/media/` (`session.c`, `decoder.c`, `video_queue.c`, `audio_pipe.c`, `av_clock.c`, `timing_csv.c`) | **A** | FFmpeg VA-API/CPU decode, `timerfd` pacer, lock-free `spa_ringbuffer`, `swr` drift comp |
| `src/render/` + `shaders/` (`cpu_renderer.c`, `vk_renderer.c`, `gl_renderer.c`, `slate.c`, `preview_bridge.c`) | **A** | Dedicated GPU thread, SPIR-V/GLSL EWA/Lanczos/NV12 shaders, DMA-BUF sync fences |
| `src/output/` + `src/receiver_test/` (`pw_context.c`, `pw_camera.c`, `pw_mic.c`, `v4l2_sink.c`) | **A** | PipeWire control/RT threads, SPA negotiation, V4L2 ioctls, independent test receiver |
| `src/core/` (`controller.c`, `adb_parse.c`, `nearby_correlator.c`, `pair_flow.c`, `capture_profile.c`, `device_profile.c`, `composition.c`, `config_schema.c`, `diagnostics_model.c`, `redaction.c`) | **B** | Pure C17 domain semantics, deterministic state reducer, revision fencing, strict correlation, allowlist redaction |
| `src/ui/` + `data/style.css` (`app_window.c`, `theme.c`, `device_chooser.c`, `capture_page.c`, `preview_widget.c`, `devices_page.c`, `settings_page.c`, `diagnostics_page.c`, `receiver_dialog.c`, `qr_gen.c`) | **B** | Exact implementation of `docs/UI_SPEC.md`, GTK4 widgets, flat CSS, portal themes, AT-SPI accessibility, state copy |
| `tests/` — pure core/reducer/schema/correlator/UI tests | **B** | Adversarial edge-case coverage against the 20 UI invariants |
| `tests/` — fake-backend, PipeWire, GPU shader, protocol fuzz, timing tests | **A** | Real PipeWire/Vulkan/EGL/sanitizer execution on the Linux host |

---

## 3. Execution Waves

1. **Wave 1 (Phase 1 — Contracts & Scaffold):** Freeze all 15 headers in `include/tdc/` (Agent A authors 5 systems headers + Meson/test scaffold; Agent B authors 10 domain/state headers + pure core reducer/parsers/composition), compile-verify with strict C17 warnings + ASan/UBSan.
2. **Wave 2 (Phase 2 — Early PipeWire + GTK4 Feasibility):** Agent A builds real PipeWire synthetic `MemFd` `Video/Source` + 48 kHz `Audio/Source` (testing `Audio/Source` vs `Audio/Source/Virtual` on openSUSE WirePlumber) + minimal local receiver; Agent B builds GTK4 4-page shell + theme + output strip + test dialog skeleton. Gate: live synthetic video + slate + mute silence verified end-to-end.
3. **Wave 3 (Phases 3–4 — ADB Inventory & Unified Wireless/QR):** Agent A implements `adb_client.c`, `mdns_provider.c` (`avahi-client`), and `pair_executor.c`; Agent B implements `adb_parse.c`, `nearby_correlator.c`, `pair_flow.c`, `device_chooser.c`, and `devices_page.c` (including QR popover & manual disclosure).
4. **Wave 4 (Phases 5–6 — `scrcpy-tdc` + Reference CPU Media Pipeline):** Agent A delivers `scrcpy-tdc`, `scrcpy-server-tdc`, FFmpeg CPU decode, stable-anchor `timerfd` pacing, audio ring, and CPU reference composer; Agent B wires Capture inspector, draft/effective settings, audio meter/mute UI, and preview mailbox.
5. **Wave 5 (Phases 7–8 — GPU/DMA-BUF + V4L2 + Resilience):** Agent A builds VA-API + Vulkan/SPIR-V 4 scalers + EGL fallback + DMA-BUF sync + `v4l2loopback` + daemon restart recovery; Agent B adds `GdkDmabufTextureBuilder` import, zoom/pan gestures, visibility fencing, and Settings/error recovery.
6. **Wave 6 (Phases 9–10 — Diagnostics, Audit & Release Qualification):** Agent A delivers full receiver test, CSV traces, sanitizers, and RPM packaging; Agent B delivers Diagnostics stage table, incremental log, allowlisted redaction, accessibility/mixed-DPI verification, and adversarial review of all 20 invariants (`INV-01`–`INV-20`).
