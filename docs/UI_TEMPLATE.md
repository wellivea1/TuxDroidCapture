# TuxDroid Capture — Final Robust UI Template & Acceptance Contract

**Status:** Authoritative implementation and visual verification template  
**Synthesized from:**
- Headless GTK 4.24.2 `Xvfb` baseline screenshots & widget allocation tree dump (KDE Plasma Breeze Dark `~/.config/gtk-4.0/` environment)
- Concurrent GPT-6.3-Astra (`xhigh`) audits `astra_ui_audit_1` (Shell, Theme, Capture, Preview, Device Chooser) and `astra_ui_audit_2` (Devices, Settings, Diagnostics, Receiver Dialog, QR)
- Original UX contract in [docs/UI_SPEC.md](UI_SPEC.md)

**Implementation scope** includes the native shell in `src/ui/`, the Mixer page in `src/agent/mixer.py` and shared styles in `data/style.css`. The public C headers remain in `include/tdc/`.

---

## 1. Root-Cause Summary (Baseline Defects Confirmed)

| ID | Severity | Confirmed Defect | Source |
|---|---|---|---|
| **DEF-01** | **P0** | `output_strip` explodes to **513 px** tall (62% blank void) because `selectable_label()` enables `wrap=TRUE` + `PANGO_WRAP_WORD_CHAR` inside a `GtkGrid`; GTK4 height-for-width measures 1-char minimum width -> 26 stacked lines (`Gtk-WARNING: min height 513 > natural height 68`). Crushes Capture to 140 px and Devices/Settings to 70 px. | `src/ui/app_window.c` |
| **DEF-02** | **P0** | Same `PANGO_WRAP_WORD_CHAR` `GtkGrid` explosion in Diagnostics pipeline summary (**341 px** minimum height instead of ~90 px) plus unadaptive `GtkPaned` pushes Diagnostics window minimum to **1159–1399 px** tall. | `src/ui/diagnostics_page.c` |
| **DEF-03** | **P0** | Memory corruption / crash when opening **Pair with QR**: `g_signal_connect_object(..., G_CONNECT_SWAPPED)` passes `GtkPopover *` as `Wireless *` to `wireless_qr_opened()`. | `src/ui/devices_page.c` |
| **DEF-04** | **P0** | Capture inspector collapses to **196 px** wide: `GTK_POLICY_NEVER` ignores `min_content_width=336` in GTK 4.24.2 `gtk_scrolled_window_measure()`. | `src/ui/capture_page.c` |
| **DEF-05** | **P0** | App opens in **Light theme** on KDE Plasma Breeze Dark because `theme.c` never checks `gtk-application-prefer-dark-theme`, and only styles `app->root` rather than `GtkWindow`. | `src/ui/theme.c` |
| **DEF-06** | **P0** | Launching `tuxdroid-capture` outside the repo root fails to locate `data/style.css` and falls back to a tiny 40-line stylesheet that boxes every status badge. | `src/main.c`, `src/ui/theme.c` |
| **DEF-07** | **P0** | `.tuxdroid row:selected label` overrides labels inside child `GtkButton`s in selected Device rows -> **white text on white background** (`Probe` button becomes an illegible blank white rectangle). | `data/style.css`, `src/ui/devices_page.c` |
| **DEF-08** | **P1** | Double outer spacing (`.td-page { padding: 12px }` + GTK C margins `12..20px`) wastes 24–40 px per edge; `.td-section` has a `1px` border with `0px` internal padding. | `data/style.css`, all pages |
| **DEF-09** | **P1** | Widespread CSS class & GTK4 node mismatches (`expander > title` -> `expander-widget > box > title`, `passwordentry` -> `entry.password`, `.td-stage-table`/`.td-log`/`.td-device-list`/`.td-meter`/`.td-badge`/`.td-toolbar`, missing `switch` CSS, nested `0.95em` log compounding, `.td-action-band` misused on Diagnostics top toolbar). | `data/style.css`, all pages |
| **DEF-10** | **P1** | Preview HUD overlays centered placeholder and exceeds preview min-width; hiding preview leaves a giant expanding black void instead of reclaiming workspace. | `src/ui/preview_widget.c`, `src/ui/capture_page.c` |
| **DEF-11** | **P1** | `Outputs` strip mounted globally across all 4 pages instead of Capture-only (duplicates Settings → Outputs and robs compact height from Devices/Diagnostics); `Copy` sits 500 px away from the output label. | `src/ui/app_window.c` |
| **DEF-12** | **P1** | Device chooser closed button puts a 500 px blank gap between device title and route; popover shows grey `viewport` inside white `contents` with double margins, boxed `.flat` rows, and an unbounded 559 px natural height. | `src/ui/device_chooser.c`, `data/style.css` |
| **DEF-13** | **P1** | Settings has 24 px inter-section gaps, stretched full-width dropdowns, unaligned captions/timing, and hides `Save settings` at the bottom of Dependencies instead of a persistent footer. | `src/ui/settings_page.c` |
| **DEF-14** | **P1** | Receiver dialog defaults to `710×630` (taller than 540 px compact window), clips evidence rows mid-line, has zero card padding, double footer dividers, and auto-highlights `tuxdroid.camera` on open. | `src/ui/receiver_dialog.c` |
| **DEF-15** | **P1** | Fresh-launch default size is `1040×700` instead of `1120×720`; `Alt+V` focuses unfocusable `GtkBox`; duplicate `app->mute_toggle` ownership between Capture and Outputs. | `src/ui/app_window.c`, `src/ui/capture_page.c` |

---

## 2. Design Tokens, Theme Isolation & Spacing Scale

### 2.1 Visual Language (Preserved from `UI_SPEC.md`)
- Flat, single-color native Linux utility surfaces (`border-radius: 0–2px` ordinary controls, crisp `1px` borders, zero decorative shadows/gradients/glass).
- Preserve exact Dark, Light, High-Contrast Dark, and High-Contrast Light color tokens (`--td-bg`, `--td-surface`, `--td-nav`, `--td-text`, `--td-muted`, `--td-border`, `--td-control-border`, `--td-accent`, semantic `--td-success/info/warning/error`, `--td-preview: #000000`).

### 2.2 Theme & CSS Ownership Rules
1. **Window-level scope:** Apply `.tuxdroid` + `.td-theme-dark`/`.td-theme-light` + optional `.td-high-contrast` directly to **`GtkApplicationWindow`** and **`app->receiver_dialog`**, and apply `.td-root` to their top content `GtkBox`. Scope widget rules beneath `.td-root` (and explicit popover selectors) so native CSD window controls are never disturbed.
2. **Dark theme resolution order:**
   1. High-contrast detection (portal `contrast == 1` or GTK `gtk-interface-contrast` / theme name).
   2. Explicit app `TdcColorScheme` (`TDC_COLOR_DARK` / `TDC_COLOR_LIGHT`) when ordinary contrast is active.
   3. Explicit XDG Desktop Portal `color-scheme` (`1` = dark, `2` = light).
   4. GTK 4.20+ `gtk-interface-color-scheme`.
   5. GTK `gtk-application-prefer-dark-theme == true` (critical for KDE Plasma Breeze Dark!).
   6. `gtk-theme-name` substring fallback (`dark` / `inverse`).
   7. Light palette fallback.
3. **Provider priority & validation:** Register CSS at `GTK_STYLE_PROVIDER_PRIORITY_APPLICATION` (600). Connect `GtkCssProvider::parsing-error` before loading and treat any parse error as a test failure.
4. **Always-available stylesheet:** Compile the complete `data/style.css` into an auto-generated C header (`embedded_style.h`) as the compiled-in fallback, and also check `/proc/self/exe`-relative paths in `src/main.c`.

### 2.3 Unified Spacing & Typography Scale (Logical GTK Pixels)
- **Spacing tokens:** `2px` (tight rows), `4px` (inline micro-gaps), `6px` (form row gaps), `8px` (standard gaps & compact page inset), `10px` (inspector padding), `12px` (standard page inset, section padding, column gap), `16px` (major 2-column gutter).
- **Single inset owner:** `.td-page` has `padding: 12px` (`8px` under `.td-compact-layout`). **Page root widgets set `0` C margins.**
- **Typography:** Inherit user desktop font (`Noto Sans 10` on host). Never nest relative `em` reductions; use `rem` (`1rem` body/section titles, `1.12rem` dialog title, `0.95rem` secondary/hints/numeric, `0.92rem` timing labels, `1rem monospace` diagnostics log) with `font-feature-settings: "tnum" 1` on numeric readouts.

---

## 3. Global Window Shell Template

```text
+---------------------------------------------------------------------------------+
| Capture  Mixer  Devices  Settings  Diagnostics  ● ADB ● Capture ● Camera ● Mic  |  <- 44px (56px compact)
+---------------------------------------------------------------------------------+
|                                                                                 |
|                              ACTIVE PAGE                                        |  <- vexpand=TRUE (fills 100%)
|                                                                                 |
+---------------------------------------------------------------------------------+
| [Capture-only: Compact Outputs Strip]                                           |  <- ~64px, visible ONLY on Capture
+---------------------------------------------------------------------------------+
| Ready to start.                                        [Details] [Start Capture]|  <- 46px
+---------------------------------------------------------------------------------+
```

### Shell Budgets (Logical Pixels)
| Region | Compact `800×540` | Default `1120×720` | Wide `1440×900` | `vexpand` |
|---|---:|---:|---:|:---:|
| Top Navigation Bar | 44–56 | 44 | 44 | `FALSE` |
| Active Page Stack | 374–438 | 566 (Capture) / 630 (others) | 746 (Capture) / 810 (others) | `TRUE` |
| Outputs Strip (Capture only) | 64 | 64 | 64 | `FALSE` |
| Bottom Action Band | 46 | 46 | 46 | `FALSE` |

### Shell Invariants
- Fresh-launch default size (clean state dir): **`1120×720`**.
- Minimum top-level window measurement: **`<= 800×540`** on EVERY page!
- `GtkStack`: `hhomogeneous = FALSE`, `vhomogeneous = FALSE`, `transition = NONE`.
- `TdcNavigation`: Stable tab widths (`min-width: 64px` regular / `48px` compact, constant `font-weight: 500`), trailing-aligned status strip that uses stable measured category widths so status text changes never cause layout jumps.
- Bottom Action Band: Operation message uses `wrap=TRUE`, `PANGO_WRAP_WORD_CHAR`, `ellipsize=END`, `lines=2` with full text in tooltip. Primary action button `min-width: 128px`, `min-height: 32px`, right-aligned.
- **No `PANGO_WRAP_WORD_CHAR` labels inside `GtkGrid` anywhere in the app without explicit `width_chars` / single-line ellipsize!**

---

## 4. Per-Page Structural Templates

### 4.1 Capture Page (`src/ui/capture_page.c`, `preview_widget.c`, `device_chooser.c`, `app_window.c`)

```text
Device [ Pixel 9 Pro · USB · Authorized         ▾ ] [↻]   Source [ Camera | Screen ]
+----------------------------------------------------+ +---------------------------+
| Output preview        [−] [100% ▾] [+] [ Hide ]    | | Source settings           |
+----------------------------------------------------+ | Camera     [Automatic  ▾] |
|                                                    | | Profile    [1080p30    ▾] |
|                                                    | +---------------------------+
|                 LIVE OUTPUT PREVIEW                | | Audio                     |
|                   (black canvas)                   | | Source     [Phone mic  ▾] |
|                                                    | | Input      [=====---]  —  |
|                                                    | | [ ] Mute output      Live |
|                                                    | +---------------------------+
|                                                    | | Live transform            |
|                                                    | | Rotation   [0°         ▾] |
|                                                    | | Framing    [Fit        ▾] |
|                                                    | | [ ] Horizontal mirror     |
|                                                    | | [Reset view]              |
|                                                    | | ▸ Advanced                |
+----------------------------------------------------+ +---------------------------+
Outputs   ● Camera Available  TuxDroid Camera [Copy]    ● Mic Available  TuxDroid Microphone [Copy]   ☐ Mute  [Test input]
```

- **Workspace Allocation (`TdcCaptureWorkspace` custom `GtkLayoutManager` or measured container):**
  - Usable width `U = page_width - 2 * page_inset`.
  - Inspector outer width `I = clamp(288, round((U * 0.30) / 8) * 8, 360)` -> **`288px`** at 800, **`328px`** at 1120, **`360px`** at 1440.
  - Preview outer width `P = U - gap - I` -> **`488px`** at 800 (62%), **`756px`** at 1120 (69%), **`1044px`** at 1440 (74%).
  - **Hidden Preview State:** Collapse the black canvas completely (`visible = FALSE`) into a single `36px` top strip (`Preview hidden · Virtual outputs continue independently.` + `[Show preview]`), allowing the Inspector to take the full workspace cleanly (width-capped to `680px` centered) with zero black void!
- **Preview Panel:**
  - `GtkBox.td-preview` (vertical, `1px` border):
    - `GtkBox.td-preview-header` (`34px`, `border-bottom: 1px`): `Output preview` title (left) + compact HUD `[−] [100% ▾] [+] [Hide]` (right). Never overlaps placeholder or video!
    - `GtkOverlay.td-preview-body` (`vexpand=TRUE`, `#000000` bg, `:focus-within` 2px inset outline): `GtkDrawingArea` + `GtkPicture` + centered placeholder.
- **Inspector:**
  - Compact aligned rows (`label + compact timing badge` paired cleanly with `control`), bounded dropdown factories (`ellipsize=END` in button, full strings in popup), `.td-audio-meter` + `.td-meter-value`, error borders on `dropdown.error > button` and `.td-dimensions.error spinbutton`.
- **Outputs Strip (Capture-only, `<= 68px` height, `<= 96px` with V4L2):**
  - Single-line ellipsized selectable labels (`wrap=FALSE`, `ellipsize=END`, tooltip shows full name/path).
  - Compact `[Copy]` immediately adjacent to each output name (NO 500 px gap!).
  - Single-row V4L2 entry when enabled (`● V4L2 Available | /dev/video10 [Copy]`).
  - Trailing `☐ Mute` + `[Test input]` + compact status readout.
- **Device Chooser (`device_chooser.c`):**
  - Closed button displays `Pixel 9 Pro · USB · Authorized` naturally inline (left-aligned, ellipsized cleanly, zero 500 px blank gap!).
  - Popover: single `10px` padding, transparent internal `viewport`, borderless `.td-device-row` hover rows, hidden empty `connected` box, dynamic max height `min(460, floor(0.68 * window_height)) - chrome`, borderless `.td-device-action` footer button.

### Mixer page (`src/agent/mixer.py`, `src/agent/monitor.py`)

The scene toolbar stays above a scrollable two-column grid. The input column occupies three fifths of the grid. Output and A/V sync share the remaining two fifths. Form popovers use a single surface. The scene picker retains an inset list with a highlighted active row.

The **Session limit** checkbox controls the minutes field. With no limit the field is disabled. Show the active countdown or “No time limit” when permissions are granted. The action band offers an immediate stop during monitoring. See [Agent access](MIXER.md#agent-access) for persistence and revocation.

### 4.2 Devices Page (`src/ui/devices_page.c`, `qr_gen.c`)
- **P0 Fix:** Fix `wireless_qr_opened` signal connection (remove `G_CONNECT_SWAPPED`, lookup `Wireless *` from `root` object data, run before `qr_start()`).
- **Responsive 2-column / Stacked layout:**
  - At usable width `>= 960px`: Left `58%` (`Connected devices` list + `Device details` panel + `▸ USB setup`) | `16px` gutter | Right `42%` (`Nearby wireless phones` + `▸ Manual IP:port`).
  - Below `960px` (compact `800×540`): Single vertical column (`GTK_POLICY_NEVER` horizontally, zero horizontal overflow).
- **Device rows:** Stable 4-part layout (`Name + #id` | `USB/Wi-Fi` badge | `Authorization` | trailing `Select / Probe / Disconnect` button group). Selected row colors ONLY `.td-row-text` labels with `--td-on-accent`; buttons inside selected rows retain normal button background/foreground contrast!
- **Empty states:** Hide `list` and `wireless->list` when empty (zero dead gap); compact non-expanding 6-digit PIN entry; aggregate manual address validation.
- **QR Popover:** Assign `.td-pair-popover`, single `208–240px` QR sizing owner, crisp integer device-pixel rendering with 4-module quiet zone.

### 4.3 Settings Page (`src/ui/settings_page.c`)
- **Structure:** Outer vertical `GtkBox` -> `GtkScrolledWindow` (`GTK_POLICY_NEVER` horizontally, `vexpand=TRUE`) containing a centered width-limited (`max-width: 860px`) stack of bordered `.td-section` cards (`12px` internal padding, `12px` section gap, `8px` row gap) + **persistent bottom `.td-page-footer` (`44px`)** holding `save_status` and `Save settings` outside the scroller!
- **Aligned Form Grids:** Each section uses a `GtkGrid` with aligned caption column (`176px` via shared `GtkSizeGroup`), bounded control widths (`dropdown` max ~`320px`, path entry flexible up to `460px`), and right-aligned `.td-timing` column (`Live` / `Next start`).
- **Clean Section Cards:** Remove redundant `GtkSeparator` directly beneath section titles; style `GtkSwitch` cleanly; place discovered V4L2 inventory lines inside a `▸ Loopback inventory` disclosure so the Outputs section stays compact.

### 4.4 Diagnostics Page (`src/ui/diagnostics_page.c`)
- **Top Toolbar:** `.td-diagnostics-actions` (NO top border, `32px` height): `[Timing trace]` + status + `[Copy redacted diagnostics]` + `[Save redacted diagnostics…]`.
- **Pipeline Summary Card (`.td-section.td-pipeline-summary`, `<= 112px` height):**
  - 3-column grid (2-col on narrow) with **single-line ellipsized value labels** (full text in tooltip; zero `PANGO_WRAP_WORD_CHAR` height blowup!).
  - Clean 3-cell video summary strip (`Source`, `Output`, `Target playout delay`).
- **Stage Metrics Table & Log:**
  - **Pinned sticky header row** above `GtkScrolledWindow` synchronized via shared column `GtkSizeGroup`s (header never scrolls away!).
  - **Full mode** (usable width `>= 860px` AND usable height `>= 440px`): Vertical `GtkPaned` with `8px` visible splitter handle, initialized to `58%` stages / `42%` log on first valid allocation (never overwriting user drag!).
  - **Compact mode** (`800×540` or constrained): Compact segmented switcher `[ Stages | Log | Pipeline ]` switching a `GtkStack` (`vhomogeneous=FALSE`) so `min_height` easily fits `<= 420px` inside `800×540` with **zero GTK size warnings**!
  - **Log:** `.td-diagnostics-log` with single `font-size: 1rem` monospace (no `0.95em` compounding), `GTK_WRAP_WORD_CHAR` in compact mode.

### 4.5 Test Input Receiver Dialog (`src/ui/receiver_dialog.c`)
- **Bounded initial size:** `min(700, parent_w - 32)` × `min(600, parent_h - 48)` (fits cleanly inside `800×540`!).
- **Single scroll container:** Header title + description + 2 side-by-side `.td-section` cards (`12px` padding, aligned `Test camera`/`Test microphone` buttons at bottom of equal-height grid) + compact `Local receiver evidence` grid (`12px` col gap, `4px` row gap, zero `PANGO_WRAP_WORD_CHAR` blowup) + scope note all inside the scroller.
- **Single footer boundary:** `.td-page-footer` outside scroller with progress + `Cancel test` + `Close` (remove redundant `GtkSeparator` above footer).
- **Focus hygiene:** Never auto-select `tuxdroid.camera` text on open; focus the active test/close button cleanly.

---

## 5. Automated Geometry & Visual Acceptance Gates (`tests/test_ui_layout.c`)

Every iteration is checked against BOTH rendered PNG screenshots (inspected visually) and automated Xvfb GTK4 assertions:

| Gate | Requirement |
|---|---|
| **UI-G01** | Zero GTK criticals, zero GTK allocation/measure warnings, zero CSS parsing errors. |
| **UI-G02** | Clean-state startup window size is `1120×720`. |
| **UI-G03** | Top-level window measures `min_width <= 800` and `min_height <= 540` across all five pages (`Capture`, `Mixer`, `Devices`, `Settings`, `Diagnostics`). |
| **UI-G04** | `GtkStack` has `hhomogeneous == FALSE` and `vhomogeneous == FALSE`; only `page_stack` expands vertically among direct shell children. |
| **UI-G05** | `output_strip` height `<= 76px` (standard) and visible ONLY on `Capture` page. |
| **UI-G06** | `Capture` preview occupies `>= 58%` of workspace width and `>= 85%` of workspace height when visible; inspector allocated `288–360px` (`~328px` at `1120×720`). |
| **UI-G07** | `Capture` preview header controls fit strictly inside preview header bounds and do not overlap the preview placeholder body. |
| **UI-G08** | Hiding preview collapses preview height to `<= 44px` control strip (zero giant black void). |
| **UI-G09** | `Diagnostics` pipeline summary height `<= 120px`; table header stays outside vertical scroll viewport; window height stays `720px` at `1120×720` and `540px` at `800×540`. |
| **UI-G10** | `Devices`, `Settings`, and `Receiver Dialog` have zero horizontal scroll overflow (`upper - lower <= page_size + 1.0`). |
| **UI-G11** | Dark theme `.td-theme-dark` resolves immediately on `GtkApplicationWindow` when `gtk-application-prefer-dark-theme=true` (Breeze Dark host). |
| **UI-G12** | Opening and dismissing **Pair with QR** succeeds cleanly with zero crashes or GTK warnings. |
| **UI-G13** | Selected device row buttons retain distinct foreground/background contrast (not `--td-on-accent` on `--td-surface`). |
| **UI-G14** | `Device Chooser` popover height respects `<= 480px` (standard) and `<= 380px` (compact). |
| **UI-G15** | `Receiver Dialog` fits inside parent bounds at both `1120×720` and `800×540` with footer actions visible. |
