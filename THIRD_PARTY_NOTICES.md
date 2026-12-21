# Third-Party Notices

TuxDroid Capture is licensed under the **GNU General Public License v3.0 or later** ([`LICENSE`](LICENSE)).

TuxDroid Capture integrates with or draws mathematical references from the following third-party components. Original upstream license terms remain intact for each component:

- **scrcpy** (Apache-2.0): Android camera/display/microphone capture transport and upstream server base extended by `android-server/TdcPhysicalCameras.java`.
- **FFmpeg** (`libavcodec`, `libavformat`, `libavutil`, `libswresample`, LGPL-2.1+): Linked dynamically via system `pkg-config` libraries for video decoding and audio resampling.
- **PipeWire & SPA** (MIT): Linked dynamically via `libpipewire-0.3` for userspace virtual camera and virtual microphone publication.
- **GTK4, GLib, GIO, Cairo, Pango** (LGPL-2.1+ / MPL-1.1): Native Linux desktop interface and text/slate rendering.
- **Avahi** (LGPL-2.1+): Optional event-driven mDNS service discovery for Android Wireless Debugging.
- **mpv** (LGPL-2.1+ / New BSD `filter_kernels.c` reference): Mathematical EWA Lanczos sharp Jinc parameters and bounded-queue / upload principles informed independent C/GLSL shaders; neither `libmpv` nor `libplacebo` is linked.
- **QR Code Generator** (MIT, when vendored/linked): Local in-memory QR matrix generation for Android Wireless Debugging QR pairing.
