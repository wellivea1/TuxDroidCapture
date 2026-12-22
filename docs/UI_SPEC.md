# TuxDroid Capture
## Native GNU/Linux UI/UX implementation specification

| Property | Specification |
|---|---|
| Application name | TuxDroid Capture |
| Repository | `TuxDroidCapture` |
| UI/UX author | GPT-6.3-Astra (`xhigh`) |
| Specification version | 1.0 |
| Reference implementation | WinDroid Capture 0.3.0-dev.3 |
| Target platform | GNU/Linux, Wayland and X11 |
| Application framework | C17, GTK4, GLib/GIO, embedded CPython with PyGObject for Mixer |
| Media integration | PipeWire, optional v4l2loopback |
| Rendering | Vulkan, OpenGL/EGL, DMA-BUF, VA-API |
| Android integration | ADB, managed scrcpy capture client, Camera2 |
| Primary design direction | Compact, flat, native desktop capture workspace |
| Document status | Proposed implementation contract |

This specification uses the attached running application screenshot as the visual baseline, the two concept images as references for information hierarchy, and the embedded source as the behavioral baseline.

Where the existing implementation and its earlier written specification disagree, this document defines the intended Linux behavior explicitly.

The proposed dimensions, timeouts, performance budgets and Linux-specific implementation decisions are design requirements for the new application. They have not been validated against a running Linux build or physical hardware.

---

# 1. Before vs. after flaw audit

## 1.1 Design direction

TuxDroid Capture should immediately feel familiar to a WinDroid Capture user.

The five-page workspace, compact controls, large black preview, restrained blue selection, independently scrollable source inspector and persistent capture action remain recognizable.

The most substantial improvements concern connection, information hierarchy, audio, output verification and consistency between live settings.

### Core interaction objective

A user with an authorized USB phone should be able to launch the application and start capture with **one deliberate click**.

A user with a previously paired wireless phone should be able to connect and start capture with **two deliberate clicks**, directly from Capture.

A user pairing a new wireless phone should never need to understand the relationship between ADB's pairing and connection ports unless automatic discovery is unavailable.

## 1.2 Detailed flaw audit

| ID | Existing behavior | Linux redesign |
|---|---|---|
| DEV-01 | `UI_MDNS_LIST` exposes raw `IP:port · Pair` and `IP:port · Connect` entries. | Correlate service announcements into a single actionable nearby-phone row. |
| DEV-02 | `UI_MDNS_USE` requires the user to press **Fill field**. | Remove the control and its entire interaction model. Actions operate directly on discovered endpoints. |
| DEV-03 | Choosing an mDNS item can populate an address before an explicit action. | Highlighting a row has no connection side effects. Endpoint selection happens internally when the user invokes an action. |
| DEV-04 | Pairing and connecting require separate user actions. | **Pair & Connect** automatically performs pairing, connection, authorization verification and optional Capture selection. |
| DEV-05 | Connected devices require an additional **Use selected device** step. | A successful explicit connection can select that exact transport immediately. Existing connected rows activate directly. |
| DEV-06 | Wireless discovery runs primarily while Devices is open and capture is inactive. | Maintain one background discovery service shared by Capture and Devices throughout the application lifetime. |
| DEV-07 | Pairing and connection services are correlated using the first matching host prefix. | Maintain structured service identities, network-interface scope, expiry and ambiguity detection. Never choose an arbitrary candidate. |
| DEV-08 | No QR pairing path exists. | Add **Pair with QR** using an ephemeral Android Wireless Debugging QR payload and matching mDNS pairing announcement. |
| DEV-09 | Manual networking fields occupy permanent space. | Place them inside a compact, collapsed **Manual address:port** disclosure. |
| DEV-10 | Device selection and inspection require separate controls. | Direct row activation selects an eligible transport while idle. A compact inspector exposes identity and troubleshooting information. |
| DEV-11 | Device list rebuilds can disrupt selection and focus. | Use stable transport-backed GTK list models and incremental changes. |
| DEV-12 | Matching phone models can be visually ambiguous. | Include transport type and a stable local disambiguator in every selection surface. |
| DEV-13 | USB setup is a blocking information dialog. | Use expandable, contextual setup guidance within Devices. |
| DEV-14 | A general busy state can disable unrelated operations. | Track session, discovery, connection, probe and local-test operations independently. |
| CAP-01 | Digital zoom appears in a combobox, preview header and separate reset button. | Give zoom one owner, the interactive preview HUD. |
| CAP-02 | Capture's scaling selector writes both `preview_scaler` and `pipeline_scaler`. | Give the two scaling settings separate, exclusive controls in Settings → Video. |
| CAP-03 | Camera rotation uses `UI_ORIENTATION`, while screen rotation moves into Advanced. | Keep **Output rotation** in the same main inspector position in both modes. |
| CAP-04 | Screen orientation and output rotation share ambiguous implementation responsibilities. | Give them distinct controls and transformation stages. |
| CAP-05 | Source settings can trigger automatic restarts without informing the user beforehand. | Mark each applicable setting **Live**, **Restart** or **Next start**. |
| CAP-06 | Selecting a different video source during capture can restart the session despite the earlier specification requiring a lock. | Lock Device and Video source throughout active session transitions. |
| CAP-07 | Numeric edits commit individually on focus loss. | Validate related edits as a group and coalesce changes into one restart. |
| CAP-08 | Invalid numeric text can become zero, which has meaningful behavior in screen mode. | Distinguish invalid input from intentional Native or zero-valued settings. |
| CAP-09 | A long operation notice is truncated beside navigation. | Reserve the top-right area exclusively for semantic status. Present actionable messages in the bottom action band. |
| CAP-10 | The running screenshot shows an apparently unselected device alongside connected transport information. | Derive the selector, status and inspector from one authoritative selected-transport object. |
| CAP-11 | Bulky Windows input rows consume preview space. | Replace them with a compact Linux Outputs strip. |
| CAP-12 | Read-only edit boxes visually resemble editable fields. | Present selectable output names as labels with contextual Copy buttons. |
| CAP-13 | The microphone is treated primarily as an installation problem. | Provide a native PipeWire audio source, live level meter and output mute control. |
| CAP-14 | No independent mute exists. | **Mute output** publishes silence while retaining phone microphone capture. |
| CAP-15 | The saved-profile indicator exists but is hidden. | Surface pending, failed and saved changes through a compact inspector status line. |
| CAP-16 | The preview is geometrically tied to a hardcoded 16:9 canvas. | Derive the canvas from the active output aspect and preserve source geometry within it. |
| CAP-17 | The receiver test primarily reports process success or failure. | Verify actual video and audio samples through an independent local receiving client. |
| SET-01 | Windows camera registration and installation dominate Settings. | Replace them with actual PipeWire node state and optional v4l2loopback configuration. |
| SET-02 | Microphone driver signing guidance consumes an entire section. | Remove Windows driver installation and signing concepts completely. |
| SET-03 | Dependency handling exposes multiple confusing client paths. | Detect a compatible ADB installation and managed scrcpy client automatically. Keep overrides available. |
| SET-04 | Multiple settings can be resent using stale snapshots. | Use per-setting updates with revisions and acknowledged effective values. |
| SET-05 | Pacing, scaling and requested format have different application semantics without a consistent presentation. | Group them under Video with explicit application timing. |
| DIA-01 | Diagnostics primarily describe Windows components. | Expose Linux media graph, decoder, GPU import, PipeWire and V4L2 observations. |
| DIA-02 | Unknown measurements may appear indistinguishable from meaningful zero values. | Use explicit **Unknown**, **Not measured**, **Not requested** and **Unavailable** values. |
| DIA-03 | Refreshing an entire log buffer can disrupt reading. | Append bounded, batched log entries while preserving selection and scroll position. |
| DIA-04 | Command copying and diagnostics can expose local identifiers. | Produce redacted display commands and structured, redacted diagnostic exports. |
| UI-01 | Hand-painted Win32 controls require extensive repaint and focus management. | Retain GTK widget behavior and accessibility, with narrowly scoped flat CSS. |
| UI-02 | Fixed-width layouts and end ellipses can hide important text. | Use measured minimum widths, responsive reflow and accessible full values. |
| UI-03 | A generic **Cancel operation** action obscures what is being canceled. | Use operation-specific actions, including **Cancel probe**, **Cancel start** and **Cancel reconnect**. |
| UI-04 | The dark concept uses red for stopped states. | Use neutral gray for all intentional idle and off states. |
| UI-05 | Custom blinking scrollbar focus is platform-specific. | Use stable GTK keyboard focus indication, including high-contrast support. |
| UI-06 | The generated concepts contain outdated branding, illustrative device states and invalid address examples. | Use consistent TuxDroid branding, real runtime evidence and valid numeric addresses. |

---

# 2. Design system and visual tokens

## 2.1 Visual philosophy

The application should look like a compact professional Linux multimedia utility.

Its visual character should come from alignment, typography, predictable geometry and clear operational state.

### Required appearance

- Flat, single-color surfaces.
- Crisp one-logical-pixel borders and dividers.
- Square panels.
- Controls with a maximum ordinary corner radius of 2 logical pixels.
- Compact native dropdowns with visible arrows.
- Ordinary desktop checkbox controls.
- Clearly distinguished selected rows and tabs.
- A restrained blue accent.
- Small semantic status dots accompanied by explicit text.
- A black video canvas in every appearance mode.
- Subdued secondary text.
- Consistent spacing between related fields.
- Native platform window decorations.

### Prohibited appearance

- Rounded dashboard cards.
- Oversized onboarding panels.
- Floating action buttons.
- Pill-shaped switches and segmented controls.
- Decorative gradients.
- Glass effects.
- Background blur.
- Decorative drop shadows.
- Large branded banners.
- Excessive whitespace.
- Unnecessary illustrations.
- Animated status backgrounds.
- Decorative icons in every field.
- Permanent instructional paragraphs consuming capture space.
- Custom-painted window decorations imitating Windows.

The visual density should remain close to the running WinDroid Capture screenshot.

## 2.2 Color system

The normal palettes retain the actual RGB values from `theme.c`, with additional tokens for interactive control boundaries, hover states and keyboard focus.

### Primary palette

| GTK CSS variable | Dark | Light | Purpose |
|---|---|---|---|
| `--td-bg` | `#191B1E` | `#F3F3F3` | Main window and page background |
| `--td-surface` | `#25282C` | `#FFFFFF` | Controls, entries and menus |
| `--td-nav` | `#101215` | `#E5E8EC` | Navigation and table headers |
| `--td-text` | `#E8EAED` | `#202020` | Primary text |
| `--td-muted` | `#9EA6B0` | `#5F656D` | Secondary information and idle states |
| `--td-border` | `#464C54` | `#BFC4CB` | Decorative rules and panel outlines |
| `--td-control-border` | `#808B98` | `#737B86` | Interactive control boundaries |
| `--td-accent` | `#005FB8` | `#005FB8` | Selected tabs and primary action |
| `--td-on-accent` | `#FFFFFF` | `#FFFFFF` | Text on blue surfaces |
| `--td-accent-hover` | `#096BC9` | `#0055A6` | Hovered primary action |
| `--td-accent-pressed` | `#004887` | `#004887` | Pressed primary action |
| `--td-hover` | `#30353B` | `#E9EDF2` | Ordinary control hover |
| `--td-pressed` | `#343B43` | `#DCE3EB` | Ordinary pressed control |
| `--td-focus` | `#73B7FF` | `#005FB8` | Keyboard focus |
| `--td-warning` | `#F4BD59` | `#8A5700` | Attention or recoverable limitation |
| `--td-success` | `#6BDF8D` | `#137333` | Confirmed successful state |
| `--td-info` | `#73B7FF` | `#005A9E` | In-progress state |
| `--td-error` | `#FF7D7D` | `#B3261E` | Actual failure |
| `--td-preview` | `#000000` | `#000000` | Video canvas |
| `--td-preview-text` | `#DCDCDC` | `#DCDCDC` | Canvas placeholder |
| `--td-meter-track` | `#343A40` | `#DCE1E6` | Audio meter track |

The stronger control-border token is an intentional Linux refinement. The original divider color remains appropriate for structural separation, while interactive boundaries require stronger contrast.

### High-contrast palette

Use the desktop's accessible theme colors whenever available. The following values define fallback palettes for environments that request high contrast without supplying usable semantic theme colors.

| GTK CSS variable | High-contrast dark | High-contrast light |
|---|---|---|
| `--td-bg` | `#000000` | `#FFFFFF` |
| `--td-surface` | `#000000` | `#FFFFFF` |
| `--td-nav` | `#000000` | `#FFFFFF` |
| `--td-text` | `#FFFFFF` | `#000000` |
| `--td-muted` | `#E6E6E6` | `#202020` |
| `--td-border` | `#FFFFFF` | `#000000` |
| `--td-control-border` | `#FFFFFF` | `#000000` |
| `--td-accent` | `#FFFF00` | `#003F91` |
| `--td-on-accent` | `#000000` | `#FFFFFF` |
| `--td-focus` | `#00FFFF` | `#000000` |
| `--td-success` | `#80FF80` | `#005A00` |
| `--td-info` | `#80DFFF` | `#003F91` |
| `--td-warning` | `#FFFF80` | `#684000` |
| `--td-error` | `#FF9999` | `#900000` |
| `--td-preview` | `#000000` | `#000000` |
| `--td-preview-text` | `#FFFFFF` | `#FFFFFF` |

High-contrast hover and pressed states use the desktop's selection and inversion behavior.

When the system mandates a monochrome appearance, all semantic states may share the system foreground color. Their textual values continue to convey their meaning.

### Contrast requirements

- Normal text should meet a minimum contrast ratio of 4.5:1.
- Essential graphical indicators and control boundaries should meet 3:1.
- Focus indicators must remain distinguishable from their surrounding surfaces.
- Disabled controls must retain legible labels and accessible explanations.
- Never reduce the opacity of an entire parent container to represent a disabled child.

## 2.3 Semantic status colors

| Semantic tone | Color token | Example states |
|---|---|---|
| Neutral | `--td-muted` | Stopped, Off, Unselected, Idle, Not checked |
| Ready | `--td-success` | Connected, Available, Live, Forwarding, Verified locally |
| Pending | `--td-info` | Checking, Starting, Stopping, Pairing, Restarting |
| Attention | `--td-warning` | Unauthorized, Waiting, Reconnecting, Muted, Unsupported, Unavailable |
| Failure | `--td-error` | Failed, Offline, connection lost during capture, output failure |

### Status-dot specification

- Diameter of 6 logical pixels.
- Circular shape.
- Four logical pixels between the dot and label.
- Four logical pixels between the label and its value.
- At least 12 logical pixels between groups.
- Category label in secondary text.
- State value and dot in their semantic color.
- State values remain readable in monochrome.

Example appearance:

```text
● ADB Connected    ● Capture Stopped    ● Camera Available    ● Mic Off
```

In the example, Connected and Available are green. Stopped and Off are neutral gray.

## 2.4 Typography

Use the desktop's configured GTK/Pango font.

Do not distribute or depend on Segoe UI.

| Element | Target size | Weight |
|---|---:|---:|
| Body text | 10–11 pt | 400 |
| Field labels | 10–11 pt | 400 |
| Button captions | 10–11 pt | 400 |
| Selected tab | 10–11 pt | 500–600 |
| Section headings | 10–11 pt | 600 |
| Status values | 10 pt | 400–500 |
| Secondary information | 9.5–10 pt | 400 |
| Setting timing labels | 9–10 pt | 500 |
| Diagnostics log | 9.5–10 pt | 400, monospace |
| Audio meter values | 9–10 pt | Tabular numerals |
| Preview HUD | 10 pt | 500, tabular numerals |

Common desktop font preferences such as Cantarell, Inter, Noto Sans, Ubuntu and DejaVu Sans should all produce acceptable layouts.

Numeric readouts should use tabular figures where supported to prevent horizontal movement.

## 2.5 Spacing and geometry

All dimensions are GTK logical pixels.

| Token | Value |
|---|---:|
| Base spacing unit | 4 |
| Tight spacing | 4 |
| Related-field gap | 6 |
| Ordinary control gap | 8 |
| Section gap | 12 |
| Major section gap | 16 |
| Page padding | 12 |
| Inspector padding | 10 |
| Panel divider | 1 |
| Ordinary control border | 1 |
| Keyboard focus outline | 2 |
| Ordinary control height | 28–30 |
| Compact button height | 28 |
| Primary button height | 34 |
| Main tab height | 34–36 |
| Settings tab height | 28–30 |
| Standard table row | 30–32 |
| Wireless action row | 36–40 |
| Maximum ordinary control radius | 2 |
| Dropdown arrow allocation | 24 |

Widget natural sizes take precedence when desktop typography requires more room.

## 2.6 Theme selection

Settings → Appearance contains exactly three user-selectable choices.

```text
Appearance  [ System                         v ]
```

- System
- Light
- Dark

### Resolution order

1. Resolve the desktop's high-contrast preference.
2. Apply accessible system colors or a high-contrast fallback when requested.
3. Apply an explicit Light or Dark selection when ordinary contrast is active.
4. Resolve System through `org.freedesktop.portal.Settings`.
5. Fall back to GTK desktop preferences if the portal is unavailable.
6. Use the application light palette when no preference can be determined.

Monitor the portal's appearance namespace, including `color-scheme` and `contrast` when available, and respond to runtime preference changes.

Applying a theme must preserve:

- Capture state.
- Preview frames.
- Open page.
- Selected device.
- Inspector scroll position.
- Keyboard focus.
- Unsaved dependency edits.

A theme change never reconstructs the media pipeline.

---

# 3. Window shell, navigation and global chrome

## 3.1 Window configuration

| Property | Requirement |
|---|---|
| Window title | TuxDroid Capture |
| Initial client size | 1040 × 700 |
| Preferred compact desktop minimum | 960 × 640 |
| Absolute responsive minimum | 800 × 540 |
| Resizable | Yes |
| Maximizable | Yes |
| Window decorations | Native GTK/compositor decorations |
| Initial page | Capture |
| Initial capture state | Stopped |
| Default source | Phone camera |
| Default audio | Off |
| Default preview visibility | Visible |
| Default appearance | System |
| Default reconnect | Off |

The 1040 × 700 initial client size preserves the existing application's visual scale.

The additional 800 × 540 responsive layout accommodates smaller Linux displays and constrained tiling-window-manager arrangements.

Remember the last useful window size and maximized state. Allow the window manager or compositor to determine placement.

## 3.2 Global structure

```text
+-------------------------------------------------------------------------------+
| TuxDroid Capture                                                  _   []   X  |
+-------------------------------------------------------------------------------+
| Capture  Mixer  Devices  Settings  Diagnostics   ADB  Capture  Camera  Mic    |
+-------------------------------------------------------------------------------+
|                                                                               |
|                                                                               |
|                            ACTIVE PAGE                                        |
|                                                                               |
|                                                                               |
|                                                                               |
+-------------------------------------------------------------------------------+
| Operation message or contextual guidance                 [ Start capture ]    |
+-------------------------------------------------------------------------------+
```

The shell contains three application-owned regions.

1. Persistent navigation and status bar.
2. Active page.
3. Persistent operation and capture-action bar.

Only the central page changes when navigating.

## 3.3 Navigation bar

### Standard geometry

| Element | Target |
|---|---:|
| Navigation band | 42 high |
| Left inset | 12 |
| Main tab width | 104–112 |
| Main tab height | 36 |
| Top inset | 6 |
| Status area inset | 12 |
| Bottom rule | 1 |

The five tabs appear in this order.

1. Capture
2. [Mixer](MIXER.md)
3. Devices
4. Settings
5. Diagnostics

The original four pages retain their Ctrl shortcuts. Mixer uses Ctrl+5. It has a scene toolbar, a list of input channels and a separate column for output gain, limiting and A/V sync. Input meters run for every connected source, whether or not capture is live, a receiver is connected or the channel is muted. A muted channel uses the muted tone. The Agent access menu controls remembered permissions and the optional session timer.

The selected tab uses the blue accent background and white text.

Unselected tabs use the navigation background, normal foreground and shared vertical dividers.

The first tab retains a complete left edge. The bottom edge of the tabs aligns exactly with the navigation bar's shared divider.

No animated sliding selection indicator.

### Standard navigation example

```text
+----------+---------+----------+-------------+--------------------------------------+
| Capture  | Devices | Settings | Diagnostics | o ADB Connected   o Capture Live     |
|          |         |          |             | o Camera Available   o Mic Forwarding|
+----------+---------+----------+-------------+--------------------------------------+
```

At sufficient width, the four status groups occupy one centered horizontal row.

When their measured natural width exceeds the available space, they reflow into a two-by-two arrangement.

At narrow widths, the complete status strip moves beneath the tabs.

Status values are never truncated to preserve a particular row height.

## 3.4 Global status contract

The four indicators answer different questions.

| Indicator | Meaning |
|---|---|
| **ADB** | Is the selected Android transport connected and authorized? |
| **Capture** | Is the selected source session producing a healthy media stream? |
| **Camera** | Is TuxDroid's primary virtual video output available? |
| **Mic** | What is the effective state of the requested phone microphone output? |

An illustrative healthy idle state is:

```text
● ADB Connected   ● Capture Stopped   ● Camera Available   ● Mic Off
```

An illustrative live state is:

```text
● ADB Connected   ● Capture Live   ● Camera Available   ● Mic Forwarding
```

A camera can be Available while capture is Stopped.

A live source can have no receiving application connected.

A microphone can exist in PipeWire while audio capture remains Off.

These combinations are valid and must remain representable.

Selecting a status group opens the corresponding Diagnostics stage or a small explanatory popover with a **View diagnostics** action.

## 3.5 Operation and primary action bar

Replace the existing permanently truncated top-right notice with a dedicated bottom area.

```text
+--------------------------------------------------------------------------------+
| Ready to start.                                             [ Start capture ]  |
+--------------------------------------------------------------------------------+
```

### Geometry

| Element | Target |
|---|---:|
| Default band height | 52 |
| Expanded message height | Up to 76 |
| Outer horizontal padding | 12 |
| Primary button minimum width | 144 |
| Primary button height | 34 |
| Message-to-button separation | 16 |
| Top border | 1 |

The primary action remains aligned to the bottom-right corner on every page.

### Operation message rules

- The left side displays one concise, complete user-facing sentence.
- Ordinary success messages disappear after four seconds.
- Errors remain until resolved, replaced by a more relevant error or explicitly dismissed.
- Actionable warnings remain while their condition is present.
- Messages may wrap across two lines.
- Longer technical detail is accessible through **Details** and Diagnostics.
- Routine capability-probe success never leaves a permanent paragraph on Capture.
- No operation message uses mid-word truncation.

For example, replace the existing message about capabilities being inspected with:

> Ready to start.

The full validation result belongs in Diagnostics.

### Message priority

1. Capture failure or privacy-affecting action.
2. Active cancellation or teardown.
3. Required setup or validation failure.
4. Reconfiguration and reconnect progress.
5. Pairing and connection progress.
6. Successful explicit user action.
7. General readiness.

A successful Copy action cannot overwrite an unresolved capture failure.

## 3.6 Primary action state machine

| Session state | Button | Enabled |
|---|---|---|
| No eligible selection | Start capture | No |
| Checking dependencies | Start capture | No |
| Probing selected source | Cancel probe | Yes |
| Ready | Start capture | Yes |
| Starting | Cancel start | Yes |
| Running | Stop capture | Yes |
| Waiting for source health | Stop capture | Yes |
| Applying live reconfiguration | Stop capture | Yes |
| Automatically restarting source | Stop capture | Yes |
| Reconnecting | Cancel reconnect | Yes |
| Stopping | Stopping… | No |
| Recoverable startup failure | Start capture | When prerequisites permit |
| Closing | Closing… | No |

The primary action is always blue when enabled.

Stop uses the same restrained blue as Start. Reserve red for failures.

An unrelated background discovery, dependency check or receiver test must never disable Stop.

## 3.7 Responsive layout

### Wide desktop

**Client width of 1200 or greater**

- Device and source selectors share one row.
- Status groups normally use one horizontal row.
- Inspector may expand to 320 logical pixels.
- Remaining horizontal space goes to the preview.
- Output details can occupy a single horizontal strip.

### Standard desktop

**Client width of 960–1199**

- Inspector width of 300–312.
- Device and source controls share a row when their natural sizes permit.
- A two-row status arrangement is permitted.
- Output strip uses two compact rows.

### Compact desktop

**Client width of 900–959**

- Inspector width of approximately 280.
- Device and source rows separate when required.
- Navigation and status may occupy distinct rows.
- Secondary information moves into expandable details.
- Preview shrinks proportionally.

### Narrow desktop

**Client width below 900, or insufficient measured content width**

- Use a single-column central scroller.
- Device and source controls remain at the top.
- Preview precedes Outputs and Source settings.
- Source settings becomes an inline expandable section.
- Retain a usable preview allocation of approximately 220 logical pixels high when space permits.
- Keep the primary action outside the scroller.

Responsive decisions must also consider actual font measurements and translated labels.

## 3.8 Keyboard shortcuts

| Shortcut | Action |
|---|---|
| `Ctrl+1` | Capture |
| `Ctrl+2` | Devices |
| `Ctrl+3` | Settings |
| `Ctrl+4` | Diagnostics |
| `Ctrl+5` | Mixer |
| `Alt+1` through `Alt+9` | Recall a scene while Mixer is visible |
| `Ctrl+S` | Save the active mixer scene |
| `Ctrl+Page Up` / `Ctrl+Page Down` | Previous or next main page |
| `F6` / `Shift+F6` | Cycle major interface regions |
| `Alt+D` | Focus the Capture device selector |
| `Alt+V` | Focus Video source |
| `Alt+A` | Focus the persistent primary action |
| `F5` | Refresh device and output observations |
| `Ctrl+M` | Toggle microphone output mute when available |
| `Ctrl+Shift+P` | Show or hide preview |
| `Enter` | Activate focused action or accept an edit |
| `Space` | Toggle focused checkbox or button |
| `Escape` | Cancel the active local edit, pairing interface or popover |
| `Ctrl+C` | Copy selected text |
| `Ctrl+Q` | Request normal application shutdown |
| `F1` | Open contextual help |

### Preview-focused shortcuts

| Shortcut | Action |
|---|---|
| `+` / `=` | Increase output zoom |
| `-` | Decrease output zoom |
| `0` | Reset zoom and pan |
| Arrow keys | Pan the visible image |
| `Shift` + arrow keys | Pan with a larger step |
| `Enter` | Open zoom adjustment interface |

**There is no unconditional global Start shortcut.**

Enter activates Start only when Start holds focus. Escape never implicitly stops an active video session while the user is editing a field.

---

# 4. Simplified device and wireless connection UX

This is the most important interaction redesign.

## 4.1 Connection model

Use a single application-wide device manager.

Capture, Devices and Diagnostics observe the same underlying device and connection models.

```text
                    +------------------------+
                    |   Device manager       |
                    +------------------------+
                       |       |         |
                   ADB track   |     Avahi / mDNS
                       |       |         |
                       +-------+---------+
                               |
                    +------------------------+
                    | Transport inventory    |
                    | Nearby phone inventory |
                    | Connection operations  |
                    +------------------------+
                         |        |       |
                      Capture  Devices  Diagnostics
```

The application maintains three separate concepts.

| Concept | Purpose |
|---|---|
| Physical phone identity | Optional stable association for a phone's profile and friendly name |
| Transport identity | The exact authorized USB, wireless or local ADB route |
| Discovery identity | A temporary correlation of nearby mDNS services |

A physical phone can have multiple transport identities.

A discovery identity becomes a trusted connected transport only after ADB establishes the actual authorized connection.

## 4.2 Transport identity contract

Each connected transport records:

- Stable internal row identifier.
- ADB serial.
- Current ADB transport ID.
- Transport type.
- Authorized state.
- Friendly model name.
- Android version when known.
- Associated wireless endpoint when applicable.
- Last observed timestamp.
- Source capability revision.
- Optional verified physical-phone association.

Example connected transports:

```text
Pixel 10 Pro XL    USB      Authorized    Transport 4
Pixel 10 Pro XL    Wi-Fi    Authorized    Transport 7
```

Both entries remain visible.

The application never silently switches between them.

Capability probes, capture starts, reconnect attempts, local details and targeted disconnects operate against the selected exact transport.

### Transport ID changes

ADB transport IDs may change after a USB replug or ADB reconnection.

Rebinding is permitted when the same previously verified device identity and transport type are uniquely identifiable.

Rebinding must invalidate transport-specific capability observations.

A matching model name alone is insufficient.

## 4.3 Capture device selector

Replace the simple device dropdown with a native, menu-button-backed device chooser.

### Closed state

```text
Device  [ Pixel 10 Pro XL · USB · Authorized              v ]
```

The selected transport type is always visible.

For duplicate devices, include a short local identifier.

```text
Pixel 10 Pro XL · Wi-Fi · #7
Pixel 10 Pro XL · USB · #4
```

Full local identity is available in the selector details and Devices inspector.

### Expanded state

```text
+------------------------------------------------------------+
| CONNECTED                                                  |
|                                                            |
| > Pixel 10 Pro XL          USB       Authorized             |
|   Pixel 10 Pro XL          Wi-Fi     Authorized             |
|   Galaxy S24               USB       Unauthorized          |
|                                                            |
|------------------------------------------------------------|
| NEARBY WIRELESS                                            |
|                                                            |
|   Pixel 9                  Wi-Fi           [ Connect ]     |
|   Android phone            Wi-Fi       [ Pair & Connect ]  |
|                                                            |
|------------------------------------------------------------|
|   Connect wireless...                                      |
|   Manage devices...                                        |
+------------------------------------------------------------+
```

Rules:

- Clicking an authorized connected row selects it immediately.
- Clicking an unauthorized entry exposes its recovery instructions.
- Clicking **Connect** performs the connection.
- Clicking **Pair & Connect** opens the inline code flow for that row.
- **Connect wireless…** opens the shared wireless connection interface anchored to Capture.
- **Manage devices…** opens the Devices page.
- Successful selection dismisses the chooser and restores focus logically.
- Every action is available through keyboard navigation.

No separate **Use selected device** action exists.

## 4.4 Automatic selection

Automatic selection must never initiate media capture.

### Selection priority

When idle, with no user-cleared selection:

1. Retain the existing exact authorized transport.
2. Restore the last selected exact authorized transport if uniquely identifiable.
3. Select the sole authorized transport when exactly one exists.
4. Otherwise leave the selector unselected.

A successful user-initiated connection may select the newly connected transport immediately.

This behavior is controlled by the session preference **Select devices after connecting**, enabled by default.

Explicitly clearing the selector suppresses automatic selection until the user makes another selection or deliberately initiates a connection.

During a running session, a newly connected phone may appear in the inventory. It cannot replace the active transport.

## 4.5 USB connection flow

### Authorized phone

```text
USB cable connected
        |
        v
ADB transport observed
        |
        v
Authorization verified
        |
        v
Select eligible transport
        |
        v
Probe camera or display capabilities
        |
        v
Ready to start
```

The Capture page updates automatically.

```text
Device        [ Pixel 10 Pro XL · USB · Authorized       v ]
Video source  [ Phone camera                             v ]

Ready to start.                               [ Start capture ]
```

The user presses Start capture.

### Unauthorized phone

```text
Device        [ Pixel 10 Pro XL · USB · Unauthorized     v ]

Unlock your phone and allow USB debugging.     [ USB setup ]
```

The application continues observing authorization changes.

After the phone grants authorization, begin capability probing automatically.

### No detected USB phone

Show a compact empty state in Devices.

```text
No Android device detected.

[ USB setup ]    [ Connect wireless ]
```

Expanded USB setup:

```text
v USB setup
  1. Enable Developer options on your phone.
  2. Enable USB debugging.
  3. Connect a data-capable USB cable.
  4. Unlock the phone and approve the debugging prompt.

  [ Check again ]
```

Linux USB access failures receive distinct guidance concerning device permissions or distribution-provided Android udev rules.

Do not suggest restarting ADB as a routine USB troubleshooting action.

## 4.6 Background wireless discovery

Discovery begins after the device manager initializes.

It remains active across all five pages.

### Discovery providers

Preferred providers:

1. Avahi through the session's available service discovery interface.
2. Compatible ADB mDNS enumeration.
3. Manual addressing when discovery is unavailable.

Observe:

```text
_adb-tls-connect._tcp
_adb-tls-pairing._tcp
```

Collect structured service information.

| Field | Purpose |
|---|---|
| Service instance name | Service correlation and QR matching |
| Service type | Pairing or connection |
| SRV target | Advertised host identity |
| Address family | IPv4 or IPv6 |
| Resolved address | Connection candidate |
| Network interface | Prevent cross-interface ambiguity |
| Port | Actual advertised service port |
| TTL and timestamps | Expiry handling |
| Provider | Avahi or ADB |
| Correlation confidence | Determines whether automatic chaining is safe |

Discovery is limited to service discovery and explicit user-entered destinations.

No subnet scanning.

### Discovery frequency

- Prefer event-driven Avahi updates.
- For an ADB polling fallback, use approximately five-second intervals.
- Temporarily increase observation frequency during an explicit pairing operation when necessary.
- Deduplicate equivalent results from multiple providers.
- Coalesce bursts of discovery updates before changing visible rows.
- Expire services using their observed lifetime.

Background discovery must never produce disruptive operation messages during ordinary capture.

## 4.7 Unified nearby-phone correlation

The user sees one phone row whenever the available evidence supports a unique correlation.

Example discovery information:

```text
_adb-tls-pairing._tcp   192.168.1.42:37123
_adb-tls-connect._tcp   192.168.1.42:40517
```

Visible result:

```text
Pixel 10 Pro XL       Wi-Fi       Pairing available     [ Pair & Connect ]
```

The separate endpoints remain accessible in technical details.

### Correlation priority

1. Verified association with a previously connected phone.
2. Unique matching service or device identity.
3. Unique matching resolved target and network interface.
4. Unique same-host pairing and connection candidates within the current discovery lifetime.

If multiple plausible connection services remain, refuse automatic selection of an arbitrary endpoint.

Present:

> Paired successfully. Choose the connection endpoint for this phone.

Expose the candidates as a compact list.

A nearby phone's display name must reflect available evidence. If the phone model is unknown, display **Android phone** with an optional host disambiguator.

Discovery alone cannot establish that a phone trusts this computer.

## 4.8 Nearby wireless row states

| Observed state | Visible text | Action |
|---|---|---|
| Connection service only | Available | Connect |
| Previously paired phone with current connection service | Previously paired | Connect |
| Pairing service available | Pairing available | Pair & Connect |
| Pairing and connection services correlated | Ready to pair | Pair & Connect |
| Connect rejected because pairing is required | Pairing required | Pair with code |
| Waiting for phone pairing service | Open pairing on phone | Cancel |
| Code entry active | Enter pairing code | Pair & Connect |
| Pair operation running | Pairing… | Cancel |
| Pair successful, awaiting service | Finding connection… | Cancel |
| Connecting | Connecting… | Cancel |
| Connected and authorized | Connected | Selected or Select |
| Pairing failed | Pairing failed | Try again |
| Connection failed | Connection failed | Retry |
| Correlation ambiguous | Choose connection | Choose |
| Service expired | No longer available | Refresh |

A connected Wi-Fi route moves into Connected devices. Its corresponding nearby connection entry disappears to prevent duplicate presentations.

A separate USB route remains visible.

## 4.9 One-click Connect

### Preconditions

- A usable connection endpoint exists.
- The application has no unresolved ADB server conflict.
- The endpoint belongs to the selected discovery row.

### Interaction

```text
Pixel 10 Pro XL    Wi-Fi    Previously paired    [ Connect ]
```

The user clicks Connect.

```text
Pixel 10 Pro XL    Wi-Fi    Connecting...        [ Cancel ]
```

The backend connects to the exact advertised or explicitly entered endpoint.

Then it:

1. Observes the resulting ADB transport.
2. Verifies authorization.
3. Associates the transport with the initiating discovery row.
4. Selects it if the application is idle and selection is permitted.
5. Probes the selected source.
6. Displays **Ready to start**.

The application remains on the originating page.

A connection initiated from Capture does not require visiting Devices.

### Pairing-required response

If connection fails because the phone does not trust this computer:

```text
Pixel 10 Pro XL    Wi-Fi    Pairing required

Open Wireless debugging on your phone.

[ Pair with code ]    [ Pair with QR ]
```

Previously paired status is a convenience hint. Successful authorization remains the authoritative result.

## 4.10 Inline six-digit Pair & Connect

This is the primary manual pairing path.

### Initial state

```text
Pixel 10 Pro XL    Wi-Fi    Pairing available    [ Pair & Connect ]
```

Activating the action expands the row.

```text
+------------------------------------------------------------------------+
| Pixel 10 Pro XL          Wi-Fi                 Pairing available        |
|                                                                        |
| Pairing code  [ • • • • • • ]    [ Pair & Connect ]    [ Cancel ]     |
|                                                                        |
| Enter the six-digit code shown on your phone.                          |
+------------------------------------------------------------------------+
```

When the pairing service is already available, the code entry may appear directly in the row.

### Entry behavior

- Focus the code entry immediately.
- Accept exactly six ASCII decimal digits.
- Preserve leading zeroes.
- Use a masked entry.
- Permit pasting a valid six-digit code.
- Reject letters and malformed pasted content.
- Enable the submit action only when input is complete.
- Enter submits the code.
- Escape cancels and clears the entry.
- Do not submit merely because the sixth digit was typed.

### Internal sequence

```text
Enter six-digit code
         |
         v
Validate current pairing endpoint
         |
         v
Submit pairing operation
         |
         +---- Clear visible code immediately
         |
         v
Pairing succeeded?
     |           |
    No          Yes
     |           |
     v           v
Show error    Resolve current connection service
                    |
                    v
              Connect automatically
                    |
                    v
              Observe authorized ADB transport
                    |
                    v
              Select and probe when eligible
                    |
                    v
              Ready to start
```

The operation uses the pairing service's port for pairing and the correlated connection service's port for connection.

The user never copies or transfers either address during normal discovery.

### Pairing service unavailable

When the user invokes Pair with code before the phone advertises a pairing service:

```text
Open Wireless debugging on your phone and choose
Pair device with pairing code.

Waiting for pairing service...                       [ Cancel ]
```

When the service appears, replace the instructions with the code entry without requiring another click.

### Pair successful, connection delayed

```text
Pairing successful. Waiting for the phone's connection service...

[ Cancel ]
```

After the automatic discovery deadline:

```text
Pairing successful. The connection address is unavailable.

[ Try again ]    [ Enter connection address ]
```

Do not force the user to pair again.

## 4.11 Pair with QR

The QR workflow eliminates desktop code entry.

### Entry points

- Capture device selector → Connect wireless → Pair with QR.
- Devices → Nearby wireless → Pair with QR.

QR pairing is a global wireless pairing action because the phone's matching pairing service may only appear after scanning.

### Popover

```text
+------------------------------------------------------+
| Pair with QR                                         |
+------------------------------------------------------+
|                                                      |
| On your phone, open                                  |
| Developer options > Wireless debugging >             |
| Pair device with QR code.                            |
|                                                      |
|              +----------------------+                |
|              |                      |                |
|              |      QR CODE         |                |
|              |                      |                |
|              |   Generated locally  |                |
|              |                      |                |
|              +----------------------+                |
|                                                      |
| Waiting for your phone...                            |
| Expires in 01:42                                     |
|                                                      |
| [ Use pairing code ]                    [ Cancel ]   |
+------------------------------------------------------+
```

### QR payload

Generate the Android Wireless Debugging payload in memory.

```text
WIFI:T:ADB;S:<service>;P:<pass>;;
```

The service identifier and pairing password must be freshly generated for each pairing session using the operating system's secure randomness facilities.

Use a service identifier and character set compatible with the supported Android Wireless Debugging implementation.

### Required implementation sequence

1. Generate an ephemeral service identifier and pairing password.
2. Subscribe to the matching pairing announcement before displaying the QR image.
3. Render the locally generated QR image.
4. Wait for the phone to scan it.
5. Match the advertised `_adb-tls-pairing._tcp` service to the current QR session.
6. Resolve the exact pairing endpoint.
7. Invoke the compatible ADB pairing operation using the generated password.
8. Clear the QR image and credentials.
9. Resolve the corresponding connection service.
10. Connect and validate the authorized transport.
11. Select and probe it when eligible.
12. Dismiss the popover after success.

### Lifecycle requirements

- Initial QR lifetime of 120 seconds.
- A visible expiry countdown.
- Explicit **Generate new QR** action after expiry.
- New credentials on regeneration.
- Cancellation immediately invalidates the current application pairing attempt.
- A newly discovered unrelated pairing service must never satisfy a QR operation.
- Never send a pairing password to an ambiguous service candidate.

If the connected ADB implementation or supported Android pairing protocol cannot complete this workflow, disable QR pairing with a specific explanation and offer six-digit pairing.

### QR rendering

- Approximately 240 × 240 logical pixels.
- Solid black modules.
- Solid white background.
- Adequate QR quiet zone.
- Integer module scaling.
- No logo or branded decoration.
- No interpolation.
- No theme inversion.
- No automatic image persistence.

The QR image contains temporary credentials. It must never appear in diagnostic screenshots generated by the application, logs or exports.

## 4.12 Manual address:port fallback

The manual interface remains collapsed by default.

```text
> Manual address:port
```

Expanded:

```text
v Manual address:port
  ----------------------------------------------------------------------

  Connect to a paired phone

  Connection address  [ 192.168.1.42:40517                ] [ Connect ]

  ----------------------------------------------------------------------

  Pair a new phone

  Pairing address     [ 192.168.1.42:37123                           ]
  Pairing code        [ • • • • • • ]
  Connection address  [ 192.168.1.42:40517                           ]

  Pairing and connection ports can differ.

                              [ Pair & Connect ]      [ Cancel ]
```

### Address validation

Support:

```text
192.168.1.42:40517
android-phone.local:40517
[2001:db8::42]:40517
```

Validate:

- Nonempty destination.
- Explicit numeric port between 1 and 65535.
- Correct bracket syntax for IPv6.
- Appropriate IPv6 interface scope where required.
- No embedded command syntax.
- No URI schemes.
- No empty host.
- No placeholder port names.

Never assume port 5555.

The connection address may be omitted from manual pairing when discovery can resolve it. If resolution fails, preserve pairing success and request the connection address separately.

When pairing and connection destination hosts differ, require an explicit user-selected connection destination. Never automatically infer a cross-host association.

## 4.13 Wireless operation state machine

```text
                           +------------+
                           | Discovered |
                           +------------+
                             /        \
                            /          \
                       Connect       Pair requested
                          |                |
                          |       +--------+--------+
                          |       |                 |
                          |    Code entry       QR waiting
                          |       |                 |
                          |       +--------+--------+
                          |                |
                          |             Pairing
                          |                |
                          |          Pair successful
                          |                |
                          |       Resolve connect service
                          |                |
                          +--------+-------+
                                   |
                               Connecting
                                   |
                            Verify authorization
                                   |
                         +---------+---------+
                         |                   |
                      Connected            Failed
                         |                   |
                    Select if idle       Retry / Help
                         |
                    Probe source
                         |
                        Ready
```

Every in-progress operation has a cancellation path.

Cancellation invalidates the operation revision, prevents delayed callbacks from selecting a device and terminates only application-owned work.

### Proposed connection deadlines

| Operation | Deadline |
|---|---:|
| Pairing service wait | 60 seconds |
| QR session | 120 seconds |
| Pair command | 15 seconds |
| Post-pair connection discovery | 20 seconds |
| Connection attempt | 12 seconds |
| Transport authorization observation | 10 seconds |

Timeouts produce a recoverable state and the relevant retry action.

Do not repeatedly submit pairing credentials automatically.

## 4.14 Pairing credential handling

The following are implementation requirements.

- Pairing codes and QR passwords remain transient.
- Never store them in preferences.
- Never include them in logs.
- Never include them in diagnostics exports.
- Never include them in a displayed capture command.
- Never place them in process environment variables.
- Use protected process input or a compatible in-process pairing interface.
- Avoid exposing pairing passwords through command-line arguments.
- Clear the visible code immediately on submission.
- Clear transient secret buffers on success, failure, cancellation and timeout.
- Dispose of the generated QR texture when the pairing session ends.
- Disable ordinary text-copy behavior from masked secret entries.

Any persistent ADB trust relationship is managed by ADB and Android's pairing mechanisms.

## 4.15 ADB conflict behavior

TuxDroid must treat the existing ADB server as shared infrastructure.

At startup, establish compatibility before issuing commands that could cause an incompatible ADB client to replace an existing server.

When compatibility cannot be established safely, stop the conflicting operation.

```text
ADB version conflict

Another ADB server is already running.

Running server      41
Selected client     40

Choose a compatible ADB installation.

[ Select ADB ]    [ Check again ]    [ View details ]
```

Values above are illustrative.

Requirements:

- Never issue `adb kill-server` automatically.
- Never automatically restart a shared server.
- Never use a global disconnect command to repair one phone.
- Pass the selected compatible ADB environment consistently to managed capture processes.
- Detect and expose incompatible dependency selections before starting capture.
- Keep discovery failures separate from media failures.

Powerful repair operations belong inside explicitly invoked troubleshooting guidance.

---

# 5. Detailed page designs

## 5.1 Capture page

### Purpose

Capture is the daily workspace for selecting a phone, configuring its media source, monitoring the outgoing composition and starting or stopping capture.

It should require minimal interaction once a device profile is established.

### Standard layout

```text
+--------------------------------------------------------------------------------------+
| TuxDroid Capture                                                        _   []   X  |
+--------------------------------------------------------------------------------------+
| Capture  Mixer  Devices  Settings  Diagnostics | ADB Connected · Capture Live        |
|                                                | Camera Available · Mic Forwarding   |
+--------------------------------------------------------------------------------------+
|                                                                                      |
| Device [ Pixel 10 Pro XL · USB · Authorized v ]  Video source [ Phone camera v ] [R] |
|                                                                                      |
| Output preview                            [ 1.00x v ] [ Hide preview ]                |
| +--------------------------------------------------------+ +-----------------------+ |
| |                                                        | | Source settings       | |
| |                                                        | |-----------------------| |
| |                                                        | | Camera       Restart  | |
| |                                                        | | [ Rear automatic   v ]| |
| |                                                        | |                       | |
| |                                                        | | Profile      Restart  | |
| |                                                        | | [ Standard 1080p30 v ]| |
| |                   LIVE CAMERA IMAGE                    | |                       | |
| |                                                        | | Output rotation  Live | |
| |                                                        | | [ 0 degrees        v ]| |
| |                                                        | |                       | |
| |                                                        | | Framing          Live | |
| |                                                        | | [ Fit              v ]| |
| |                                                        | |                       | |
| |                                                        | | [ ] Mirror output     | |
| +--------------------------------------------------------+ |-----------------------| |
|                                                            | Audio         Restart | |
| Outputs                                                    | [ Phone microphone v ]| |
| ---------------------------------------------------------- |                       | |
| Camera  TuxDroid Camera       Available   [ Copy ]          | Input  [======---] -12| |
| Mic     TuxDroid Microphone   Forwarding  [ Copy ]          | [ ] Mute output       | |
|                                                            |-----------------------| |
| Local test  Not checked                    [ Test input ]   | > Advanced            | |
|                                                            +-----------------------+ |
+--------------------------------------------------------------------------------------+
| Capturing from Pixel 10 Pro XL over USB.                     [ Stop capture ]         |
+--------------------------------------------------------------------------------------+
```

`[R]` represents the compact Refresh control in this wireframe. Its accessible name and tooltip are **Refresh devices**.

The actual preview must contain a real frame from the current session or an explicit placeholder.

### Capture page geometry

| Element | Standard target |
|---|---:|
| Page padding | 12 |
| Selection toolbar | 30–32 |
| Toolbar bottom gap | 10 |
| Inspector width | 304 |
| Preview-to-inspector gap | 12 |
| Preview header | 30–32 |
| Preview-header bottom gap | 6 |
| Output strip | 72–100 |
| Preview area | Remaining left-column allocation |
| Inspector height | Full available workspace height |

The inspector aligns with the preview header and extends alongside the Outputs strip.

Unlike the existing implementation, the first two selection rows may share one horizontal toolbar. This returns additional vertical space to the preview.

## 5.2 Capture selection toolbar

Standard form:

```text
Device [ Pixel 10 Pro XL · USB · Authorized v ]  Video source [ Phone camera v ] [ Refresh ]
```

Compact form:

```text
Device        [ Pixel 10 Pro XL · USB · Authorized                  v ] [ Refresh ]
Video source  [ Phone camera                                        v ]
```

### Device selector

Uses the unified chooser defined in Section 4.

### Video source

Exactly two primary choices:

- Phone camera
- Phone screen

### Session locking

Device and Video source are locked while:

- Starting.
- Running.
- Restarting.
- Reconnecting.
- Stopping.

The selected values remain visible.

The disabled-control explanation is:

> Stop capture to change the device or video source.

Individual supported source properties remain editable during a healthy running session.

## 5.3 Camera-mode inspector

```text
+------------------------------------+
| Source settings                    |
+------------------------------------+
| Camera                    Restart  |
| [ Rear automatic · ID 0         v ]|
|                                    |
| Profile                   Restart  |
| [ Standard · 1080p / 30         v ]|
|                                    |
| Output rotation              Live  |
| [ 0 degrees                     v ]|
|                                    |
| Framing                      Live  |
| [ Fit - preserve all content    v ]|
|                                    |
| [ ] Mirror output            Live  |
+------------------------------------+
| Audio                     Restart  |
| [ Phone microphone              v ]|
|                                    |
| Input level                        |
| [===============-------]  -12 dBFS |
|                                    |
| [ ] Mute output              Live  |
+------------------------------------+
| > Advanced                         |
+------------------------------------+
```

### Camera selector

Expose actual enumerated Camera2 choices.

For supported Pixel 10 Pro XL devices, the selector should preserve the friendly physical-lens grouping.

```text
Rear automatic
Rear wide
Rear wide · crop
Rear ultrawide
Rear telephoto
Rear telephoto · crop
Front
```

The final entries depend on reported capabilities.

Where the backend provides a verified equivalent zoom ratio or crop designation, include it.

Illustrative example:

```text
Rear automatic · ID 0
Rear wide · Physical ID 2
Rear wide · 2× crop
Rear ultrawide · Physical ID 3
Rear telephoto · Physical ID 4
Rear telephoto · 2× crop
```

Camera IDs and crop support in this illustration must never be hardcoded as universal Pixel capabilities.

### Physical-lens requirements

- Expose verified physical Camera2 routes directly.
- Preserve a logical **Rear automatic** choice.
- Distinguish physical-lens selection from a crop variant.
- Do not substitute digital output zoom for a requested physical lens.
- Show an unavailable selected camera explicitly if it disappears.
- Never silently change a selected physical camera to the default rear camera.
- Reset incompatible logical hardware zoom when changing to a physical camera.
- Store lens identity through stable backend identifiers.

### Generic Android fallback

When no device-specific mapping is available:

```text
Rear camera · ID 0
Front camera · ID 1
External camera · ID 2
Camera · ID 3
```

Use reported facing and capabilities.

Avoid fabricated lens descriptions.

### Camera profiles

| Profile | Requested configuration |
|---|---|
| Standard | 1920 × 1080 at 30 FPS |
| Detail | 3840 × 2160 at 30 FPS |
| Motion | 1920 × 1080 at 60 FPS |
| Custom | User-specified dimensions and rate |

Present these as requested configurations.

Actual encoded dimensions and frame rates belong in Diagnostics.

Choosing Custom expands the relevant fields directly beneath Profile.

```text
Profile                       Restart
[ Custom                            v ]

Width             Height
[ 1920        ]   [ 1080            ]

Frame rate
[ 30                         FPS    ]
```

Changing the profile preserves the selected lens, mirror, audio preference, rotation, framing and reconnect preference.

## 5.4 Screen-mode inspector

The overall layout remains the same.

```text
+------------------------------------+
| Source settings                    |
+------------------------------------+
| Display                   Restart  |
| [ Built-in display · ID 0       v ]|
|                                    |
| Profile                   Restart  |
| [ Balanced · 1920 / 30 cap      v ]|
|                                    |
| Orientation               Restart  |
| [ Follow phone                  v ]|
|                                    |
| Output rotation              Live  |
| [ 0 degrees                     v ]|
|                                    |
| Framing                      Live  |
| [ Fit - preserve all content    v ]|
|                                    |
| [ ] Mirror output            Live  |
+------------------------------------+
| Audio                     Restart  |
| [ Off                           v ]|
+------------------------------------+
| > Advanced                         |
+------------------------------------+
```

### Screen capture workspace

```text
+--------------------------------------------------------------------------------+
| Device [ Pixel 10 Pro XL · Wi-Fi · Authorized v ]  Source [ Phone screen v ]   |
|                                                                                |
| Output preview                         [ 1.00x v ] [ Hide preview ]             |
| +-----------------------------------------------------+ +--------------------+ |
| |                                                     | | Source settings    | |
| |                    +-------------+                  | |--------------------| |
| |                    |             |                  | | Display    Restart | |
| |                    |   Android   |                  | | [ Built-in      v ]| |
| |                    |             |                  | |                    | |
| |                    |    phone    |                  | | Profile    Restart | |
| |                    |             |                  | | [ Balanced      v ]| |
| |                    |   display   |                  | |                    | |
| |                    |             |                  | | Orientation        | |
| |                    |             |                  | | [ Follow phone  v ]| |
| |                    +-------------+                  | |                    | |
| |                                                     | | Rotation      Live | |
| +-----------------------------------------------------+ | [ 0 degrees     v ]| |
|                                                         |                    | |
| Outputs                                                 | Framing       Live | |
| ------------------------------------------------------- | [ Fit           v ]| |
| Camera  TuxDroid Camera    Available       [ Copy ]      |                    | |
| Mic     TuxDroid Microphone   Off          [ Copy ]      | Audio      Restart | |
|                                                         | [ Off           v ]| |
| Local test  Video received                [ Test input ] | > Advanced         | |
|                                                         +--------------------+ |
+--------------------------------------------------------------------------------+
| Screen capture is live.                                  [ Stop capture ]      |
+--------------------------------------------------------------------------------+
```

### Display selector

Examples:

```text
Built-in display · ID 0
External display · ID 2
Display 4 · Size unknown
```

Reported resolution may be shown in the dropdown's secondary description.

Display identity is stored independently of its list position.

### Screen profiles

| Profile | Configuration |
|---|---|
| Balanced | Long edge limited to 1920, 30 FPS cap |
| Native | Native display size, 30 FPS cap |
| Motion | Long edge limited to 1920, 60 FPS cap |
| Custom | User-specified long-edge and frame-rate limits |

Custom fields:

```text
Long-edge limit
[ 1920                         px  ]
[ ] Use native display size

Frame-rate limit
[ 30                          FPS  ]
```

Represent native dimensions explicitly in the interface. The backend may use zero as its internal representation.

### Orientation

- Follow phone.
- Lock current orientation.

This setting controls the screen source's orientation behavior.

### Output rotation

- 0°
- 90° clockwise
- 180°
- 270° clockwise

This setting rotates the outgoing composition after the source orientation has been resolved.

It always occupies the same position in the common inspector.

### Screen privacy

The first explicit selection of Phone screen displays contextual guidance:

> The entire phone display, including notifications, can be captured.

Keep this information available through the source description and contextual help.

Do not permanently reduce the available preview space with a privacy paragraph.

Screen capture does not imply phone control, keyboard injection, clipboard sharing, recording or remote touch interaction.

## 5.5 Live, Restart and Next start behavior

This application needs one consistent change-application model.

### Timing labels

Use small, right-aligned text beside field labels.

```text
Camera                       Restart
[ Rear wide                       v ]

Framing                         Live
[ Fit                             v ]
```

**Live** uses the information color.

**Restart** uses the warning color.

**Next start** uses secondary text.

These are plain text labels, optionally enclosed by a one-pixel rectangular outline. They are never rounded pills.

### Application matrix

| Setting | Application timing | Scope |
|---|---|---|
| Device | Stop required | Selected transport |
| Video source | Stop required | Session source |
| Camera | Restart | Android camera source |
| Camera profile | Restart | Android camera source |
| Camera dimensions | Restart | Android camera source |
| Camera FPS | Restart | Android camera source |
| Display | Restart | Android display source |
| Screen profile | Restart | Android display source |
| Screen orientation | Restart | Android display source |
| Screen size limit | Restart | Android display source |
| Screen FPS cap | Restart | Android display source |
| Codec | Restart | Encoder and decoder |
| Video bitrate | Restart | Encoder |
| Encoder override | Restart | Encoder |
| Hardware camera zoom | Restart unless explicitly supported live | Android camera source |
| Output rotation | Live | Composition |
| Framing | Live | Composition |
| Mirror | Live | Composition |
| Digital zoom | Live | Composition |
| Pan | Live | Composition |
| Audio source | Restart | Phone audio capture configuration |
| Mute output | Live | Audio publication |
| Preview scaling | Live | Preview renderer |
| Output scaling | Live | Virtual camera renderer |
| Hide preview | Live | Preview renderer only |
| Appearance | Live | GTK application |
| Preferred output format | Next start | Publication negotiation |
| Presentation pacing | Next start | Shared presentation stage |
| Output topology | Next start or explicit idle application | PipeWire/V4L2 publication |
| Dependency paths | Explicit Apply while idle | Dependency manager |

Live describes how a valid change is applied. It does not imply that capture is already running.

### Automatic source restart

A Restart setting accepted during healthy capture performs a controlled reconfiguration.

1. Accept and validate the requested setting.
2. Save the draft revision.
3. Coalesce related edits for approximately 400 milliseconds.
4. Mark the inspector **Applying changes…**.
5. Preserve the persistent Stop action.
6. Suppress stale video and gate audio appropriately.
7. Restart the affected source components.
8. Wait for valid media from the new configuration.
9. Commit the accepted effective revision.
10. Restore Live status.

The action band displays:

> Restarting the source to apply changes…

No confirmation dialog appears for an ordinary accepted source property change.

When capture is stopped, keep the valid profile as the draft without starting any session.

### Unsaved changes

A changed setting applies at the time given above. It reaches `config.toml` only through an explicit save.

- While saved settings differ from the current ones, the Capture inspector shows a footer with **Unsaved changes** and a primary **Save settings** button. It stays outside the scrolled area and is hidden otherwise.
- Selecting a phone automatically is not a change.
- Closing the window with unsaved settings or mixer scenes opens a modal prompt in the application theme, with **Cancel**, **Discard** and **Save**. **Save** is the default. Escape cancels.
- The window closes only after the save succeeds. A failed save keeps it open and shows the reason.
- With a write-protected configuration the prompt offers only **Cancel** and **Discard**.

### Reconfiguration failure

If an ordinary setting change fails, retain the requested value as an identifiable failed draft and offer:

```text
The requested camera configuration could not start.

[ Restore previous settings ]    [ Edit settings ]
```

Do not silently restore a different lens, source or microphone mode.

A Stop request cancels all queued reconfigurations and prevents a delayed restart.

## 5.6 Advanced inspector

The Advanced disclosure expands in the same scrollable inspector.

```text
v Advanced
  ---------------------------------

  Video codec              Restart
  [ H.264                        v ]

  Video bitrate            Restart
  [ 16                      Mbps  ]

  Encoder                  Restart
  [ Automatic                    v ]

  Camera zoom              Restart
  [ 1.00                       x  ]

  ---------------------------------
  Profile saved
```

### Codec choices

- H.264
- H.265
- AV1

Only expose selectable codecs that the effective capture client, phone and decoding path can support.

Unavailable known choices may appear disabled with a reason.

### Encoder selector

Default:

```text
Automatic
```

Enumerate compatible encoders when available.

Avoid forcing users to type an encoder identifier in ordinary operation.

An advanced manual override may be exposed if the backend supports it and validates the identifier.

### Camera zoom

This is an optional hardware or Camera2 logical-camera capability.

Expose it only when:

- The selected camera supports it.
- The client can issue the request.
- A verified valid range exists.
- The selection is compatible with logical camera zoom.

Use the label **Camera zoom** and the explanation:

> Changes the phone camera's zoom before encoding.

This distinguishes it from digital output zoom.

Do not expose speculative HDR, focus, white-balance or exposure controls.

## 5.7 Interactive preview and unified zoom HUD

### Ownership

Digital output zoom has one visible control.

```text
Output preview                         [ 1.00× v ] [ Hide preview ]
```

Remove:

- The inspector digital zoom combobox.
- The separate zoom instruction label.
- The permanently visible Reset button.
- The Capture scaling selector.

The zoom value itself is a compact interactive button.

### Zoom popover

```text
+-----------------------------------+
| Output zoom                       |
|                                   |
| [ - ] [==========--------] [ + ]  |
|                                   |
| [ 2.00                     x ]    |
|                                   |
| [ Reset zoom and pan ]            |
|                                   |
| Scroll to zoom. Drag to pan.      |
+-----------------------------------+
```

The popover contains the detailed controls for the same zoom state.

### Zoom constraints

| Property | Requirement |
|---|---|
| Minimum | 1.00× |
| Maximum | 8.00× |
| Display precision | Two decimal places |
| Internal representation | Floating point |
| Mouse wheel step | Multiplicative factor of 1.15 per notch |
| Smooth scrolling | Continuous fractional accumulation |
| Reset position | 1.00×, centered |
| Double-click | Reset zoom and pan |

Optional preset marks on the slider:

```text
1.00×   1.50×   2.00×   3.00×   4.00×   6.00×   8.00×
```

They do not require a second dropdown.

### Pointer interaction

| Interaction | Behavior |
|---|---|
| Scroll over visible preview | Cursor-anchored zoom |
| Drag upward from full image | Increase zoom around the original pointer position |
| Drag downward during zoom drag | Decrease zoom |
| Drag while cropped or zoomed | Pan the image |
| Double-click | Reset zoom and pan |
| Click zoom value | Open precision adjustment |
| Hover preview | Expose the appropriate cursor |
| Pointer leaves during drag | Continue the active gesture until release |
| Escape during drag | Cancel the current gesture and restore its initial transform |

The wheel works without first clicking the preview.

The inspector's ordinary scroll gestures never change a closed dropdown value.

### Cursor behavior

- Full image visible and draggable zoom available — vertical-resize or zoom cursor.
- Pan available — open hand.
- Active pan — closed hand.
- Active zoom drag — vertical-resize cursor.

### Composition mathematics

Let:

- \(W_s,H_s\) be the oriented source dimensions.
- \(W_o,H_o\) be the output dimensions.
- \(z\) be output zoom.
- \(p_x,p_y\) be the normalized pan center.

The base scale is:

\[
s_{\mathrm{fit}}=
\min\left(\frac{W_o}{W_s},\frac{H_o}{H_s}\right)
\]

\[
s_{\mathrm{fill}}=
\max\left(\frac{W_o}{W_s},\frac{H_o}{H_s}\right)
\]

The effective scale is:

\[
s=s_{\mathrm{base}}z
\]

For cursor-anchored zoom, map the pointer position into source coordinates using the inverse of the current transform. Compute the new translation that keeps this source coordinate under the pointer after the zoom changes.

Clamp the resulting translation to valid content bounds.

When the scaled content is smaller than the output along an axis, center it along that axis.

When content exceeds the output, permit panning within the valid range.

At 1.00× with Fit, all content is centered. At 1.00× with Crop to fill, panning can remain meaningful.

The calculation must incorporate rotation, mirroring and the preview's letterboxing.

### Live output parity

Zoom and pan modify the virtual camera composition as well as the preview.

The preview may render directly from higher-resolution source pixels using the same normalized transformation. It may use a different scaling filter.

Preview resizing must never change the outgoing crop.

## 5.8 Preview visibility and placeholders

The preview is an independent consumer of the media pipeline.

### Visible and stopped

```text
+-------------------------------------------------------+
|                                                       |
|                                                       |
|                    Output preview                     |
|                                                       |
|           Choose a device and start capture.          |
|                                                       |
|                                                       |
+-------------------------------------------------------+
```

### Starting

```text
Waiting for the first source frame…
```

### Reconfiguring

```text
Applying source changes…
```

### Preview hidden

```text
Preview hidden

Virtual outputs continue independently.
```

If capture is stopped, use **Preview hidden** alone.

### Renderer failure

```text
Preview unavailable

[ Retry preview ]    [ View diagnostics ]
```

If publication remains healthy, retain the live Capture status and show:

> Preview unavailable. Virtual output is still running.

### Suspension conditions

Suspend the preview consumer when:

- Hide preview is selected.
- The active page is not Capture.
- The application is minimized.
- The preview widget becomes unmapped.
- Application teardown begins.

Never suspend the actual virtual camera or microphone because of these events.

## 5.9 First-class Linux audio

Audio is a permanent, clearly labeled inspector section.

### Disabled state

```text
Audio                         Restart
[ Off                              v ]
```

### Enabled state

```text
Audio                         Restart
[ Phone microphone                 v ]

Input level
[======================------] -9 dBFS

[ ] Mute output                  Live
```

### Muted state

```text
Audio                         Restart
[ Phone microphone                 v ]

Input level
[===============-------------] -18 dBFS

[x] Mute output                  Live

Phone microphone is still active.
```

### Source choices

- Off.
- Phone microphone.

Do not include unimplemented audio sources.

### Audio behavior

| Condition | Phone microphone | PipeWire output |
|---|---|---|
| Audio Off | Closed | Silence or inactive node |
| Audio enabled, stopped | Closed | Available and idle |
| Starting | Initializing | Silence |
| Active and unmuted | Capturing | Live PCM |
| Active and muted | Capturing | Silence |
| Disconnected | Closed or being released | Silence |
| Stopping | Released | Silence |
| Required audio failed | Failed | Silence with explicit failure |

Changing Audio to Off immediately gates outgoing microphone audio before the source reconfiguration completes.

Mute is applied within the publication stage and must not trigger a source restart.

Mute survives source restarts and reconnects. A user-muted session cannot automatically become unmuted during recovery.

### Peak level meter

The meter represents the incoming phone signal before output mute.

| Property | Target |
|---|---|
| Measurement | Peak amplitude across available channels |
| Display scale | −60 to 0 dBFS |
| Update frequency | 20–30 Hz while visible |
| Peak hold | Approximately 750 ms |
| Decay | Approximately 24 dB per second |
| Ordinary region | Below −12 dBFS |
| Warning region | −12 to −3 dBFS |
| Near clipping | Above −3 dBFS |
| No samples | Empty meter and em dash |
| Valid digital silence | Floor level or −∞ dBFS |

Calculate the level using the available normalized PCM peak:

\[
L_{\mathrm{dBFS}}=20\log_{10}(\max(|x|,\epsilon))
\]

The meter is never used as proof of audio forwarding by itself.

Digital silence is a valid audio signal. A lack of PCM buffers is a separate state.

When the application is on another page, stop meter repainting while retaining low-cost backend audio health observations.

## 5.10 Compact Linux Outputs strip

Replace the Windows inputs section entirely.

### Standard layout

```text
Outputs
-----------------------------------------------------------------
Camera  TuxDroid Camera        Available          [ Copy ]
Mic     TuxDroid Microphone    Forwarding         [ Copy ]

Local test  Not checked                           [ Test input ]
```

### With compatibility output

```text
Outputs
-----------------------------------------------------------------
Camera  TuxDroid Camera        Available          [ Copy ]
Mic     TuxDroid Microphone    Forwarding         [ Copy ]
V4L2    /dev/video10           Available          [ Copy ]

Local test  Video and audio received              [ Test input ]
```

### Wide layout

```text
Outputs
-------------------------------------------------------------------------------------
Camera  TuxDroid Camera [ Copy ]    Mic  TuxDroid Microphone [ Copy ]    [ Test input ]
PipeWire available                 Audio forwarding                    Not checked
```

### Display requirements

- Output names use selectable text.
- Ordinary output names have no editable textbox appearance.
- Copy actions copy the actual usable name or device path.
- Copy actions have explicit accessible labels.
- Include status text beside each output.
- The V4L2 row appears only when the compatibility output is configured.
- Long output names can wrap or expose a complete selectable value through details.
- Unavailable outputs offer **Setup** or **Details**.

Default proposed display names:

```text
TuxDroid Camera
TuxDroid Microphone
```

Display the actual exported description when it differs.

### PipeWire publication lifecycle

The default output configuration publishes virtual nodes within the user's PipeWire session.

Where supported, keep nodes registered while the application remains open so receiving applications can discover them before capture begins.

While idle:

- Release Android camera and microphone resources.
- Publish neutral video or leave the producer deliberately inactive according to the negotiated output contract.
- Produce silence for audio requests.
- Never retain the last private camera image as idle output.

If the graph prevents idle registration, report the actual availability state and register during explicit Start.

## 5.11 Test input

The **Test input** action launches an independent local receiving client against TuxDroid's exact outputs.

It never opens unrelated physical microphones or webcams.

### Test interface

```text
+---------------------------------------------------------+
| Test input                                              |
+---------------------------------------------------------+
|                                                         |
| Camera       TuxDroid Camera                            |
|              Video samples received                     |
|                                                         |
|              +--------------------------+               |
|              |                          |               |
|              |  RECEIVED VIDEO FRAME    |               |
|              |                          |               |
|              +--------------------------+               |
|                                                         |
| Microphone   TuxDroid Microphone                        |
|              Audio samples received                     |
|              [===============-------] -14 dBFS          |
|                                                         |
| Receiving application  Local test client                |
|                                                         |
| [ Test again ]                            [ Close ]     |
+---------------------------------------------------------+
```

Use a nonblocking transient window or an expandable inline test region.

A live local test must never make Stop inaccessible.

### Test requirements

1. Resolve the application-owned camera node or explicitly selected V4L2 device.
2. Establish an independent receiver connection.
3. Request a supported format.
4. Verify receipt of valid, current-session video buffers.
5. Verify microphone PCM independently when audio is requested.
6. Present the received video.
7. Release test connections on completion or cancellation.

### Result wording

| Result | Visible output |
|---|---|
| Never tested | Not checked |
| Opening | Testing… |
| Video received | Video received locally |
| Audio received | Audio received locally |
| Both received | Video and audio received locally |
| Muted microphone | Audio received — output muted |
| Video unavailable | Camera test failed |
| Microphone unavailable | Microphone test failed |
| No valid samples | No samples received |
| Test canceled | Test canceled |

A successful local test establishes that a local receiver received the requested media.

It cannot certify that a separate conferencing application is configured correctly.

External receiving application verification remains **Unknown** unless independent evidence exists.

Invalidate current test results when the session, output identity or relevant configuration changes.

---

# 5.12 Devices page

## Purpose

Devices provides complete connection management without making it a mandatory intermediate page for ordinary capture.

### Standard layout

```text
+----------------------------------------------------------------------------------+
| Capture  Mixer  Devices  Settings  Diagnostics | ADB Connected · Capture Stopped |
|                                                | Camera Available · Mic Off      |
+----------------------------------------------------------------------------------+
|                                                                                  |
| Connected devices                                     [ USB setup ] [ Refresh ]  |
| +------------------------------------------------------------------------------+ |
| | Device                    Connection    ADB state      Android      Capture  | |
| |------------------------------------------------------------------------------| |
| | Pixel 10 Pro XL           USB           Authorized     17           Selected | |
| | Pixel 10 Pro XL           Wi-Fi         Authorized     17                    | |
| | Android phone             USB           Unauthorized   Unknown               | |
| +------------------------------------------------------------------------------+ |
|                                                                                  |
| Device details                                                                   |
| -------------------------------------------------------------------------------  |
| Pixel 10 Pro XL · USB · Transport 4                                              |
| Camera supported     Screen supported      Audio supported        [ Details ]    |
|                                                                                  |
| Nearby wireless                                           [ Pair with QR ]       |
| -------------------------------------------------------------------------------  |
| Pixel 9                 Wi-Fi      Previously paired             [ Connect ]      |
| Android phone           Wi-Fi      Pairing available      [ Pair & Connect ]      |
|                                                                                  |
| Searching for wireless devices...                                                |
|                                                                                  |
| > Manual address:port                                                            |
|                                                                                  |
+----------------------------------------------------------------------------------+
| Ready to start.                                             [ Start capture ]     |
+----------------------------------------------------------------------------------+
```

## 5.13 Connected devices table

### Columns

| Column | Standard width | Behavior |
|---|---:|---|
| Device | Flexible | Model and disambiguator |
| Connection | 100 | USB, Wi-Fi or Local |
| ADB state | 132 | Explicit authorization state |
| Android | 80 | Actual reported version |
| Capture | 106 | Selected or Active |

### Row interaction

While idle:

- Single click on an eligible connected device selects its transport.
- Enter activates the focused row.
- Arrow-key navigation updates inspection without repeatedly probing every highlighted row.
- The selected device receives a **Selected** indicator.
- The user remains on Devices.

While capture is active:

- Row selection updates inspection only.
- The active device retains its **Active** indicator.
- The capture target does not change.
- The details area explains any unavailable action.

Selection color and active-session markers are independent.

### Device ordering

1. Active transport.
2. Explicitly selected transport.
3. Other authorized USB transports.
4. Other authorized wireless transports.
5. Other supported local transports.
6. Unauthorized, offline and recently disconnected transports.

Avoid reordering while the user is interacting with a row. Apply deferred ordering after the interaction concludes.

## 5.14 Device inspector

The inspector remains compact by default.

```text
Device details
-----------------------------------------------------------------
Pixel 10 Pro XL · USB · Transport 4

Camera    Supported      Screen    Supported      Mic    Supported

[ Inspect again ]                                      [ Details ]
```

Expanded:

```text
Device details
-----------------------------------------------------------------
Device name       Pixel 10 Pro XL
Connection        USB
ADB state         Authorized
Android           17
Serial            <actual local serial>                  [ Copy ]
Transport ID      4
Camera            7 camera entries reported
Screen            1 display reported
Microphone        Probe supported
Last inspected    14:32:08

[ Inspect again ]    [ Disconnect ]    [ Troubleshooting ]
```

Values shown above are illustrative.

Technical identifiers are available locally for troubleshooting. Redact them from ordinary exports.

Actions vary by transport.

- Authorized USB — Inspect again and USB setup.
- Authorized Wi-Fi — Inspect again and targeted Disconnect.
- Unauthorized — Authorization help.
- Offline — Targeted reconnect or recovery guidance.
- Disconnected — Refresh or Connect.
- Unsupported source — Show supported alternatives.

Do not offer a routine disconnect action for a USB cable when the actual operation cannot be performed safely through the selected protocol.

## 5.15 Nearby wireless section

```text
Nearby wireless                                      [ Pair with QR ]
----------------------------------------------------------------------
Pixel 10 Pro XL      Wi-Fi      Previously paired       [ Connect ]

Android phone        Wi-Fi      Pairing available
  Pairing code       [ •••••• ]   [ Pair & Connect ]    [ Cancel ]

Galaxy S24           Wi-Fi      Connecting...           [ Cancel ]
```

Maintain one expanded pairing row at a time.

Opening another pairing flow clears the previous unsubmitted code.

Services arriving or disappearing must never move focus into a different phone's pairing entry.

### Empty state

```text
Nearby wireless                                      [ Pair with QR ]
----------------------------------------------------------------------
No wireless phones found.

Enable Wireless debugging on your phone and connect both
devices to the same network.

[ Refresh ]    [ Manual address:port ]
```

### Discovery unavailable

```text
Wireless discovery is unavailable.

You can still connect using the phone's address and port.

[ Check discovery ]    [ Manual address:port ]
```

Avoid displaying a continuously spinning indicator when the discovery service is healthy but no phones are present.

---

# 5.16 Settings page

## Information architecture

Use five compact desktop sub-tabs.

```text
[ Outputs ] [ Video ] [ Appearance ] [ Dependencies ] [ Session ]
```

Each subsection has a focused purpose.

| Subsection | Owns |
|---|---|
| Outputs | PipeWire nodes and optional V4L2 compatibility |
| Video | Preferred format, independent scalers and shared pacing |
| Appearance | System, Light, Dark and accessibility status |
| Dependencies | ADB, managed scrcpy and capability validation |
| Session | Connection selection, reconnect and ADB conflict behavior |

No separate settings page duplicates Capture's source-specific properties.

---

## 5.17 Settings → Outputs

```text
+--------------------------------------------------------------------------------+
| Outputs | Video | Appearance | Dependencies | Session                          |
+--------------------------------------------------------------------------------+
|                                                                                |
| PipeWire outputs                                                               |
| -----------------------------------------------------------------------------  |
|                                                                                |
| Virtual camera       TuxDroid Camera                         Available [ Copy ] |
| Virtual microphone   TuxDroid Microphone                     Available [ Copy ] |
| PipeWire service     Connected                                                 |
|                                                                                |
| [ Refresh outputs ]                                         [ Test input ]      |
|                                                                                |
| -----------------------------------------------------------------------------  |
| Compatibility output                                                           |
|                                                                                |
| [ ] Enable v4l2loopback                                        Next start       |
|                                                                                |
| Device              [ /dev/video10 - TuxDroid Camera                      v ]   |
| Module              Not loaded                                                 |
|                                                                                |
| A loopback device is needed for applications that require a V4L2 webcam.      |
|                                                                                |
| [ Copy modprobe command ]    [ Check again ]    [ Setup instructions ]        |
|                                                                                |
+--------------------------------------------------------------------------------+
```

### PipeWire defaults

PipeWire is the primary output mechanism.

Ordinary PipeWire camera and microphone publication occurs in the user session.

Never:

- Request root access for ordinary PipeWire publication.
- Install a Windows-style virtual camera component.
- Display microphone driver-signing warnings.
- Modify global PipeWire configuration silently.
- Change the user's default microphone or camera silently.
- Replace the phone microphone with a local hardware microphone.

If PipeWire is unavailable or graph permissions prevent publication, show the exact observed limitation.

### PipeWire node requirements

Use stable application-specific node names and readable descriptions.

| Property | Camera | Microphone |
|---|---|---|
| Application node name | `tuxdroid.camera` | `tuxdroid.microphone` |
| Default description | TuxDroid Camera | TuxDroid Microphone |
| Intended media class | `Video/Source` | `Audio/Source` |
| Lifecycle | Application-owned | Application-owned |
| Default availability | Enabled | Enabled when supported |

The node registry, negotiated formats and observed graph state remain authoritative.

A registered PipeWire camera may require receiving-application or desktop-specific compatibility handling. Expose the optional V4L2 route for applications that require a traditional webcam device.

### Optional v4l2loopback

This is a compatibility output alongside the primary PipeWire camera.

Enable it only through an explicit user action.

State presentation:

| Observation | Display |
|---|---|
| Feature disabled | Off |
| Module absent | Module unavailable |
| Module installed but unloaded | Module not loaded |
| Module loaded, no suitable device | No compatible device |
| Device inaccessible | Permission denied |
| Device occupied | Device busy |
| Writable and validated | Available |
| Publishing | Streaming |
| Write failure | Output failed |

### Copyable setup command

For an unused example device number:

```bash
sudo modprobe v4l2loopback devices=1 video_nr=10 card_label="TuxDroid Camera" exclusive_caps=1
```

The final interface generates an appropriate example from observed local device availability.

**Copy modprobe command** only places the command on the clipboard.

TuxDroid never executes `sudo`, invokes a privileged helper silently or automatically unloads an existing loopback module.

When an existing module configuration requires changes, explain that separately. Avoid suggesting a command that would disrupt an occupied device.

A failed optional V4L2 output produces a visible warning while healthy PipeWire publication continues.

---

## 5.18 Settings → Video

```text
+--------------------------------------------------------------------------------+
| Outputs | Video | Appearance | Dependencies | Session                          |
+--------------------------------------------------------------------------------+
|                                                                                |
| Video output                            Rendering                              |
| -------------------------------------   -------------------------------------- |
|                                                                                |
| Preferred output           Next start   Preview scaling                  Live  |
| [ 1920 x 1080 / 30                 v ]  [ EWA Lanczos sharp               v ]  |
|                                                                                |
| Presentation pacing        Next start   Output scaling                   Live  |
| [ Smooth                           v ]  [ EWA Lanczos sharp               v ]  |
|                                                                                |
| Buffer one frame before presentation.  GPU renderer                            |
|                                         Vulkan                                 |
|                                         Hardware decode available              |
|                                                                                |
|                                         [ View diagnostics ]                   |
|                                                                                |
| -----------------------------------------------------------------------------  |
| Receiving applications negotiate their own supported format.                   |
|                                                                                |
+--------------------------------------------------------------------------------+
```

### Preferred output format

Initial implementation choices:

- 1280 × 720 / 30.
- 1920 × 1080 / 30.
- 1920 × 1080 / 60.
- 3840 × 2160 / 30.

Default:

```text
1920 × 1080 / 30
```

Show only implemented and validated publication formats.

The preferred output defines the application's target composition and local-test request. Receiving clients may negotiate another supported format.

### Independent scaling filters

Both dropdowns contain the following four live scaling choices.

| Filter | Purpose |
|---|---|
| **EWA Lanczos sharp** | High-quality detailed resampling |
| **Lanczos 3** | High-quality reconstruction with conventional Lanczos filtering |
| **Bilinear** | Lower-computation interpolation |
| **Nearest — pixel crisp** | Nearest-neighbor sampling for pixel-accurate content |

Default both to EWA Lanczos sharp when supported by the selected renderer.

#### Preview scaling

Controls the final resampling of the preview.

#### Output scaling

Controls the outgoing virtual camera and compatibility video composition.

Each dropdown updates exactly one setting.

Changing the preview scaler must leave the output scaler unchanged.

Changing the output scaler must leave the preview scaler unchanged.

The settings model must preserve this independence across:

- Session starts.
- Source restarts.
- Theme changes.
- Reconnects.
- Application restarts.
- Concurrent settings acknowledgments.

### Presentation pacing

Offer three pacing styles.

| Choice | Behavior |
|---|---|
| Smooth | Wait long enough to cover the slowest recurring frames |
| Balanced | Wait long enough for ordinary frames, at most half a frame period beyond a typical one |
| Minimum latency | Present on arrival without intentional frame buffering |

Default to Smooth.

The setting applies on the next explicit Start.

Show active and pending values when they differ.

```text
Presentation pacing                      Next start
[ Minimum latency                              v ]

Active session uses Smooth.
```

Both preview and virtual video outputs consume the same presentation schedule.

Diagnostics separates the deliberate buffering interval from decode, rendering and publication time.

---

## 5.19 Settings → Appearance

```text
+--------------------------------------------------------------------------------+
| Outputs | Video | Appearance | Dependencies | Session                          |
+--------------------------------------------------------------------------------+
|                                                                                |
| Appearance                                                                     |
| -----------------------------------------------------------------------------  |
|                                                                                |
| Color scheme                                                        Live       |
| [ System                                      v ]                              |
|                                                                                |
| Current appearance    Dark                                                     |
| Desktop preference    Dark                                                     |
| High contrast         Off                                                      |
|                                                                                |
| -----------------------------------------------------------------------------  |
| Accessibility                                                                  |
|                                                                                |
| Uses the desktop font, text scaling and keyboard focus preferences.             |
|                                                                                |
| [ Keyboard shortcuts ]                                                         |
|                                                                                |
+--------------------------------------------------------------------------------+
```

There are no accent-color pickers, density sliders, decorative background settings or unnecessary visual customization options in the initial implementation.

When high contrast is requested by the desktop:

```text
High contrast is active through desktop accessibility settings.
```

Retain the user's ordinary Light or Dark selection for subsequent use.

---

## 5.20 Settings → Dependencies

```text
+--------------------------------------------------------------------------------+
| Outputs | Video | Appearance | Dependencies | Session                          |
+--------------------------------------------------------------------------------+
|                                                                                |
| Android Debug Bridge                                                           |
| -----------------------------------------------------------------------------  |
| Source      [ Automatic - compatible system ADB                  v ]           |
| Path        /usr/bin/adb                                         [ Browse ]    |
| Version     <detected version>                                    [ Check ]     |
| Server      Compatible                                                         |
|                                                                                |
| Managed scrcpy                                                                 |
| -----------------------------------------------------------------------------  |
| Source      [ Managed capture client                            v ]            |
| Path        <resolved managed client path>                       [ Browse ]    |
| Version     <detected version>                                                  |
| Capture     Camera, screen and audio supported                                 |
|                                                                                |
| System capabilities                                                            |
| -----------------------------------------------------------------------------  |
| PipeWire    Available        VA-API     Available      Vulkan     Available    |
| Avahi       Available        DMA-BUF    Available      EGL        Available    |
|                                                                                |
| [ Restore automatic selection ]                     [ Validate and Apply ]     |
|                                                                                |
+--------------------------------------------------------------------------------+
```

### Automatic dependency resolution

ADB resolution order:

1. Validated explicit user override.
2. Compatible installation associated with an existing shared ADB server.
3. Compatible system ADB.
4. Compatible bundled ADB, when provided.

Managed capture resolution:

1. Validated compatible explicit override.
2. Application-managed capture client and matching server resources.
3. Compatible system integration when it provides all required capture features.

An ordinary stock scrcpy executable must not be accepted as a complete replacement when the application requires private frame delivery, physical-camera extensions or other managed capture features that it lacks.

### Validation observations

Report:

- Executable exists.
- Executable is usable.
- Detected version.
- ADB protocol compatibility.
- Device discovery support.
- Wireless pairing support.
- mDNS availability.
- Managed capture interface compatibility.
- Camera capture support.
- Screen capture support.
- Audio capture support.
- Physical-lens extension support when available.
- Required companion resources.

### Editing

- Automatic detection requires no Apply action.
- Manual edits create a draft.
- **Validate and Apply** verifies the complete proposed dependency configuration.
- Preserve the previous working configuration if validation fails.
- Dependency changes are unavailable while the selected media session is active.

Display:

> Stop capture to change dependencies.

### Optional system components

Avahi, VA-API, Vulkan, EGL, DMA-BUF and v4l2loopback have individual capability states.

An unavailable optional component should produce a precise limitation and usable fallback where implemented.

---

## 5.21 Settings → Session

```text
+--------------------------------------------------------------------------------+
| Outputs | Video | Appearance | Dependencies | Session                          |
+--------------------------------------------------------------------------------+
|                                                                                |
| Device selection                                                               |
| -----------------------------------------------------------------------------  |
| [x] Select the only authorized device automatically                             |
| [x] Select devices after connecting                                            |
|                                                                                |
| Capture recovery                                                               |
| -----------------------------------------------------------------------------  |
| [ ] Reconnect the same device and transport                                    |
|                                                                                |
| Up to 3 retries. Capture can be canceled during recovery.                       |
|                                                                                |
| ADB server                                                                     |
| -----------------------------------------------------------------------------  |
| Status             Connected and compatible                                    |
| Shared server      Preserved                                                   |
|                                                                                |
| [ Check compatibility ]    [ Troubleshooting ]                                 |
|                                                                                |
| Capture always starts through an explicit Start capture action.                |
|                                                                                |
+--------------------------------------------------------------------------------+
```

### Bounded reconnect

Disabled by default.

When enabled:

- Retry only the previously verified selected transport.
- Never switch from USB to Wi-Fi.
- Never switch from Wi-Fi to USB.
- Never pair a different device automatically.
- Never assume a previous authorization remains valid.
- Preserve microphone mute.
- Preserve source and composition settings.
- Keep **Cancel reconnect** available.

Proposed retry schedule:

| Attempt | Delay after previous failure |
|---|---:|
| 1 | 1 second |
| 2 | 3 seconds |
| 3 | 6 seconds |

Apply a maximum recovery window of 45 seconds, including connection and media initialization attempts.

Successful recovery resumes only the existing user-started session.

Explicit Stop, cancellation or session closure terminates all recovery eligibility.

No setting enables automatic capture on launch or ordinary device connection.

---

# 5.22 Diagnostics page

## Purpose

Diagnostics should answer the following questions without requiring users to interpret a raw capture command.

- Which phone and transport are active?
- What configuration was requested?
- What did the phone actually deliver?
- Which decoder and rendering path are active?
- What is being published through PipeWire or V4L2?
- Has an independent receiver obtained media?
- Where are frames being delayed or dropped?

### Standard layout

```text
+-----------------------------------------------------------------------------------+
| Capture  Mixer  Devices  Settings  Diagnostics | ADB Connected · Capture Live     |
|                                                | Camera Available · Mic Forwarding|
+-----------------------------------------------------------------------------------+
|                                                                                   |
| Observed capture stages                                             [ Refresh ]   |
| +-------------------------------------------------------------------------------+ |
| | Stage                     Observed state                                      | |
| |-------------------------------------------------------------------------------| |
| | ADB transport             USB · Authorized · Transport 4                       | |
| | Source                    Phone camera · Rear wide                            | |
| | Requested configuration   1920 x 1080 / 30 · H.264 · 16 Mbps                 | |
| | Decoded stream            1920 x 1080 · H.264 · Epoch 3                      | |
| | Source health             Live · Last frame 14 ms ago                        | |
| | Hardware decode           VA-API · In use                                     | |
| | GPU composition           Vulkan · DMA-BUF import                             | |
| | Preview                   Visible · EWA Lanczos sharp                         | |
| | PipeWire camera           Available · 1 connected consumer                   | |
| | PipeWire microphone       PCM received · Forwarding                           | |
| | V4L2 compatibility        Off                                                 | |
| | Local receiving test      Video and audio received                            | |
| +-------------------------------------------------------------------------------+ |
|                                                                                   |
| Log                                               [x] Follow   [ Copy ] [ Clear ] |
| +-------------------------------------------------------------------------------+ |
| | 14:32:01  ADB transport authorized                                           | |
| | 14:32:02  Camera capabilities inspected                                      | |
| | 14:32:04  Source initialized                                                 | |
| | 14:32:04  PipeWire camera started                                             | |
| | 14:32:05  First valid video frame received                                   | |
| +-------------------------------------------------------------------------------+ |
|                                                                                   |
| [ Copy capture command ]                           [ Export redacted diagnostics ] |
+-----------------------------------------------------------------------------------+
| Capture is live.                                                [ Stop capture ]  |
+-----------------------------------------------------------------------------------+
```

All values in the wireframe are illustrative.

## 5.23 Observed-stage table

Use two primary columns.

| Column | Width |
|---|---:|
| Stage | Approximately 190–220 |
| Observed state | Remaining width |

Rows can expand into detailed information through Enter or an adjacent disclosure.

The observed-stage table occupies approximately 55% of the initial page height. The log receives the remainder.

Use a draggable horizontal split between the table and log when practical.

### Required stages and telemetry

| Stage | Required observations |
|---|---|
| ADB selection | Selected transport type, authorization, current transport ID |
| ADB server | Compatibility and ownership observations |
| Wireless discovery | Provider, operational state, active service count |
| Device profile | Generic or device-specific profile, Camera2 extension capabilities |
| Source | Camera or display identity |
| Requested configuration | Requested dimensions, frame-rate limit, codec and bitrate |
| Reported capabilities | Reported camera/display entries and relevant supported modes |
| Encoded stream | Actual codec and configuration when available |
| Decoded stream | Actual dimensions, pixel format, frame count and epoch |
| Source health | Source activity, time since content update and stream health |
| Hardware decoding | Decoder implementation, hardware device and fallback reason |
| Frame transport | DMA-BUF, imported image, GPU copy or CPU upload |
| GPU renderer | Vulkan or OpenGL/EGL, effective renderer and device |
| Composition | Rotation, framing, mirror, zoom and normalized pan |
| Preview scaling | Active scaling filter |
| Output scaling | Active scaling filter |
| Presentation pacing | Active and pending pacing values |
| Preview renderer | Visibility, rendered frames, skipped frames and render timing |
| PipeWire service | Connection and graph state |
| PipeWire camera | Node availability, negotiated format, buffer state and consumers |
| PipeWire microphone | Node availability, PCM format, incoming and outgoing buffer state |
| Optional V4L2 | Selected device path, negotiated format and write status |
| Local receiver | Current independent video and audio results |
| External receiving apps | Observed graph connections or Unknown |
| Session timing | Measured stage timings, queue wait and drop counts |
| Last failure | Stage, user-facing cause and recovery action |

### Expanded hardware details

```text
v Hardware decoding
  Decoder                 VA-API
  Device                  <reported render device>
  Codec                   H.264
  Decoded format          NV12
  Hardware surfaces       <measured count>
  DMA-BUF export          Supported
  Active transfer path    DMA-BUF import
  CPU fallback            Inactive
```

### Expanded GPU details

```text
v GPU composition
  Renderer                Vulkan
  Source format           NV12
  Output format           <negotiated format>
  DMA-BUF modifier        <reported modifier>
  Import status           Active
  Synchronization         <observed mechanism>
  GPU copies              <measured count>
  CPU uploads             <measured count>
```

### Expanded PipeWire details

```text
v PipeWire camera
  Description             TuxDroid Camera
  Node state              Streaming
  Preferred output        1920 x 1080 / 30
  Negotiated output       1280 x 720 / 30
  Video format            NV12
  Connected consumers     1
  Published buffers       <measured count>
  Repeated samples        <measured count>
  Dropped samples         <measured count>
```

### Expanded microphone details

```text
v PipeWire microphone
  Audio source            Phone microphone
  Input sample rate       <observed rate>
  Output sample rate      <negotiated rate>
  Input channels          <observed count>
  PCM received            <measured count>
  PCM submitted           <measured count>
  Output muted            No
  Underruns               <measured count>
```

### Measurement terminology

| Value | Meaning |
|---|---|
| Unknown | Relevant information could not be determined |
| Not measured | No instrument exists for this measurement |
| Not requested | The operation or feature was never requested |
| Not applicable | The field has no meaning in the current configuration |
| Unavailable | A required or optional capability cannot currently be used |
| Zero | A real observed measurement of zero |

Avoid reporting total phone-to-receiver latency unless the implementation measures the complete path.

A GPU render time is a GPU render time. An intentional pacing delay is a pacing delay.

## 5.24 Diagnostics log

### Buffer limits

Proposed default:

- Maximum 2,000 entries.
- Maximum one MiB of UTF-8 log data.
- Evict the oldest entries when either limit is reached.
- Aggregate repeated identical failures.
- Batch UI updates at approximately five updates per second.

### Log behavior

- Monospaced.
- Read-only.
- Text-selectable.
- Local timestamps.
- Clear severity distinction.
- Follow mode enabled initially.
- Scrolling upward suspends automatic following.
- Preserve selection while additional log entries arrive.
- Avoid frame-by-frame logging during normal operation.

Example:

```text
14:32:01  INFO   Authorized USB transport selected
14:32:02  INFO   Camera capabilities available
14:32:04  INFO   Starting camera capture
14:32:04  INFO   Hardware decoder initialized
14:32:05  INFO   First valid source frame received
14:32:05  INFO   PipeWire camera publication active
```

## 5.25 Copy capture command

The action copies a display-only representation of the effective capture invocation.

Use placeholders for unnecessary identifying information.

```text
scrcpy --serial <selected-device> --video-source=camera ...
```

The actual backend executes validated argument arrays.

Pairing commands and pairing secrets must never appear in this action.

If no valid capture configuration is available:

> Select and inspect a device before copying its capture command.

## 5.26 Export redacted diagnostics

Open a native save dialog.

Suggested filename:

```text
TuxDroid-diagnostics-YYYYMMDD-HHMMSS.txt
```

Include:

- Application version.
- Relevant dependency versions.
- Linux session type.
- Observed capture stages.
- Effective requested settings.
- Current media pipeline information.
- Bounded redacted log.
- Relevant error and recovery information.

Remove:

- Pairing credentials.
- QR payloads.
- ADB private material.
- Unnecessary device serial numbers.
- IP addresses and hostnames where unnecessary.
- Personal filesystem path components.
- Unnecessary receiving-application identifiers.
- Captured frames.
- Audio samples.
- Clipboard contents.

Perform redaction before text enters the export serializer. Prefer an allowlisted structured export model over relying exclusively on regular expressions.

Success message:

> Redacted diagnostics exported. No media or pairing credentials were included.

---

# 6. GTK4 widget and rendering contract

## 6.1 Technology baseline

The proposed implementation targets GTK 4.16 or newer for modern CSS variables and contemporary rendering integration.

Use C17 and GTK4 directly.

Supporting components:

- GLib/GObject.
- GIO and asynchronous subprocess handling.
- GDBus for portal and available discovery services.
- PipeWire and SPA.
- Vulkan or OpenGL/EGL.
- VA-API where supported.
- A managed scrcpy capture integration.
- A local QR encoder.
- Optional V4L2 integration.

An earlier GTK4 compatibility build may pre-resolve color tokens into generated CSS when required.

Libadwaita is optional. The application's visual design must remain independent of Adwaita-specific rounded layouts and navigation patterns.

## 6.2 Proposed widget hierarchy

```text
GtkApplication
  GtkApplicationWindow
    GtkBox (vertical)
      GtkBox / responsive header
        GtkStackSwitcher
        GtkGrid (status groups)

      GtkSeparator

      GtkStack (main pages)
        CapturePage
          GtkBox (vertical)
            GtkGrid (selection toolbar)
            GtkGrid (workspace)
              GtkBox (preview column)
                GtkBox (preview header)
                GtkOverlay (preview and placeholder)
                GtkBox (outputs strip)
              GtkFrame (source settings)
                GtkBox
                  GtkLabel (heading)
                  GtkScrolledWindow
                    GtkBox (source controls)

        DevicesPage
          GtkBox
            GtkColumnView (connected transports)
            GtkBox (device inspector)
            GtkListView (nearby wireless)
            GtkExpander (manual connection)

        SettingsPage
          GtkBox
            GtkStackSwitcher
            GtkStack
              OutputsSettings
              VideoSettings
              AppearanceSettings
              DependenciesSettings
              SessionSettings

        DiagnosticsPage
          GtkBox
            GtkPaned
              GtkColumnView (observed stages)
              GtkTextView (bounded log)
            GtkBox (diagnostic actions)

      GtkSeparator

      GtkBox (persistent action band)
        GtkLabel (operation message)
        GtkButton (contextual action)
        GtkButton (primary session action)
```

All four main pages are persistent instances.

GTK stack transitions are disabled.

Changing pages must not destroy a preview controller, source selection, captured-media session or dependency edit.

## 6.3 Widget mapping

| Feature | GTK4 implementation |
|---|---|
| Application | `GtkApplication` |
| Main window | `GtkApplicationWindow` |
| Main pages | `GtkStack` |
| Main navigation | `GtkStackSwitcher` with scoped flat styling |
| Responsive layout | `GtkGrid`, `GtkBox`, measured layout allocation |
| Structural lines | `GtkSeparator` |
| Section outline | `GtkFrame` with custom CSS |
| Headings | `GtkLabel` |
| Status groups | `GtkBox` or flat `GtkButton` with dot and labels |
| Status dot | CSS-styled decorative widget or snapshot-drawn circle |
| Primary session action | `GtkButton` |
| Device chooser | `GtkMenuButton`, `GtkPopover`, `GtkListView` |
| Device inventory | `GListStore`, `GtkSingleSelection`, `GtkColumnView` |
| Nearby phones | `GtkListView` with bound row widgets |
| Ordinary source choices | `GtkDropDown` |
| Camera and display choices | `GtkDropDown` with structured item models |
| Profile selector | `GtkDropDown` |
| Rotation selector | `GtkDropDown` |
| Framing selector | `GtkDropDown` |
| Orientation selector | `GtkDropDown` |
| Audio source | `GtkDropDown` |
| Mirror | `GtkCheckButton` |
| Mute output | `GtkCheckButton` |
| Reconnect | `GtkCheckButton` |
| Numeric configuration | `GtkSpinButton` or validated `GtkEntry` |
| Text overrides | `GtkEntry` |
| Advanced disclosure | `GtkExpander` or flat disclosure button and revealer |
| Inspector scroll | `GtkScrolledWindow` |
| Zoom HUD | `GtkMenuButton` and `GtkPopover` |
| Zoom slider | `GtkScale` |
| Zoom precision | `GtkSpinButton` |
| Preview | Custom `GtkWidget` snapshot implementation or `GtkGLArea` |
| Preview placeholder | `GtkOverlay` with opaque background and `GtkLabel` |
| Mouse wheel zoom | `GtkEventControllerScroll` |
| Preview drag | `GtkGestureDrag` |
| Double-click reset | `GtkGestureClick` |
| Pinch zoom | Optional `GtkGestureZoom` |
| Audio levels | `GtkLevelBar` and numeric `GtkLabel` |
| Output name | Selectable `GtkLabel` |
| Copy | Compact `GtkButton` and `GdkClipboard` |
| Pairing code | Protected `GtkEntry` or `GtkPasswordEntry` |
| Pairing feedback | Inline `GtkLabel` and compact `GtkSpinner` |
| QR interface | `GtkPopover` with `GtkPicture` |
| QR image | Locally generated `GdkTexture` |
| Manual fallback | `GtkExpander` |
| Dependency browse | `GtkFileDialog` |
| Dependency selection | `GtkDropDown` and `GtkEntry` |
| Diagnostics table | `GtkColumnView` |
| Diagnostics split | `GtkPaned` |
| Diagnostics log | Read-only `GtkTextView` |
| Diagnostics export | `GtkFileDialog` |
| Keyboard actions | `GAction`, `GtkShortcutController` |
| Contextual explanation | `GtkPopover` or inline disclosure |
| Local receiver test | Nonblocking transient `GtkWindow` or inline expandable widget |

## 6.4 CSS contract

Scope application styling beneath a TuxDroid root class.

The following illustrates the intended GTK4 CSS structure.

```css
.td-dark {
    --td-bg: #191B1E;
    --td-surface: #25282C;
    --td-nav: #101215;
    --td-text: #E8EAED;
    --td-muted: #9EA6B0;
    --td-border: #464C54;
    --td-control-border: #808B98;
    --td-accent: #005FB8;
    --td-on-accent: #FFFFFF;
    --td-hover: #30353B;
    --td-pressed: #343B43;
    --td-focus: #73B7FF;
    --td-success: #6BDF8D;
    --td-info: #73B7FF;
    --td-warning: #F4BD59;
    --td-error: #FF7D7D;
    --td-preview: #000000;
    --td-preview-text: #DCDCDC;
}

.td-light {
    --td-bg: #F3F3F3;
    --td-surface: #FFFFFF;
    --td-nav: #E5E8EC;
    --td-text: #202020;
    --td-muted: #5F656D;
    --td-border: #BFC4CB;
    --td-control-border: #737B86;
    --td-accent: #005FB8;
    --td-on-accent: #FFFFFF;
    --td-hover: #E9EDF2;
    --td-pressed: #DCE3EB;
    --td-focus: #005FB8;
    --td-success: #137333;
    --td-info: #005A9E;
    --td-warning: #8A5700;
    --td-error: #B3261E;
    --td-preview: #000000;
    --td-preview-text: #DCDCDC;
}

.td-hc-dark {
    --td-bg: #000000;
    --td-surface: #000000;
    --td-nav: #000000;
    --td-text: #FFFFFF;
    --td-muted: #E6E6E6;
    --td-border: #FFFFFF;
    --td-control-border: #FFFFFF;
    --td-accent: #FFFF00;
    --td-on-accent: #000000;
    --td-focus: #00FFFF;
    --td-success: #80FF80;
    --td-info: #80DFFF;
    --td-warning: #FFFF80;
    --td-error: #FF9999;
    --td-preview: #000000;
    --td-preview-text: #FFFFFF;
}

.td-hc-light {
    --td-bg: #FFFFFF;
    --td-surface: #FFFFFF;
    --td-nav: #FFFFFF;
    --td-text: #000000;
    --td-muted: #202020;
    --td-border: #000000;
    --td-control-border: #000000;
    --td-accent: #003F91;
    --td-on-accent: #FFFFFF;
    --td-focus: #000000;
    --td-success: #005A00;
    --td-info: #003F91;
    --td-warning: #684000;
    --td-error: #900000;
    --td-preview: #000000;
    --td-preview-text: #FFFFFF;
}

.tuxdroid {
    color: var(--td-text);
    background-color: var(--td-bg);
}

.tuxdroid .navigation {
    background-color: var(--td-nav);
    border-bottom: 1px solid var(--td-border);
}

.tuxdroid .section-title {
    font-weight: 600;
}

.tuxdroid .secondary {
    color: var(--td-muted);
}

.tuxdroid .inspector {
    background-color: var(--td-bg);
    border: 1px solid var(--td-border);
    border-radius: 0;
}

.tuxdroid .flat-control {
    min-height: 26px;
    padding: 0 8px;
    border: 1px solid var(--td-control-border);
    border-radius: 2px;
    background-image: none;
    background-color: var(--td-surface);
    box-shadow: none;
    color: var(--td-text);
}

.tuxdroid .flat-control:hover {
    background-color: var(--td-hover, var(--td-surface));
}

.tuxdroid .flat-control:active {
    background-color: var(--td-pressed, var(--td-surface));
}

.tuxdroid .primary-action {
    min-width: 144px;
    min-height: 32px;
    border-radius: 2px;
    background-image: none;
    background-color: var(--td-accent);
    color: var(--td-on-accent);
    box-shadow: none;
}

.tuxdroid .navigation button {
    border-radius: 0;
    background-image: none;
    box-shadow: none;
}

.tuxdroid .navigation button:checked {
    background-color: var(--td-accent);
    color: var(--td-on-accent);
}

.tuxdroid .preview {
    background-color: var(--td-preview);
    color: var(--td-preview-text);
}

.tuxdroid .status-ready {
    color: var(--td-success);
}

.tuxdroid .status-pending {
    color: var(--td-info);
}

.tuxdroid .status-neutral {
    color: var(--td-muted);
}

.tuxdroid .status-warning {
    color: var(--td-warning);
}

.tuxdroid .status-failed {
    color: var(--td-error);
}

.tuxdroid .action-band {
    border-top: 1px solid var(--td-border);
    background-color: var(--td-bg);
}

.tuxdroid .diagnostics-log {
    font-family: monospace;
}

.tuxdroid .flat-control:focus-visible,
.tuxdroid .primary-action:focus-visible {
    outline: 2px solid var(--td-focus);
    outline-offset: 1px;
}
```

This is the styling foundation. The final stylesheet must also cover disabled, destructive-error, keyboard-selected, high-contrast selection and nested GTK control nodes.

### Styling boundaries

- Style only application-owned interface elements.
- Apply the same palette to application popovers.
- Preserve GTK dropdown arrows.
- Preserve keyboard focus visibility.
- Preserve native clipboard and input-method behavior.
- Preserve AT-SPI semantics.
- Avoid globally overriding desktop file dialogs.
- Keep native scrollbar behavior.
- Do not reproduce the Win32 blinking scrollbar checker implementation.
- Ensure changing CSS providers cannot flash a light intermediate frame when dark appearance is active.

## 6.5 Application state architecture

Use distinct state domains owned by the application controller.

```text
ApplicationState
  appearance
  navigation
  dependency_state
  discovery_state
  transport_inventory
  selected_transport
  inspected_transport
  capability_snapshot
  connection_operation
  capture_session
  requested_source_profile
  effective_source_profile
  composition_state
  video_output_settings
  audio_output_state
  pipewire_state
  v4l2_state
  preview_state
  local_test_state
  diagnostics_state
```

### Required separation

| State | Meaning |
|---|---|
| Selected transport | Device the next capture would use |
| Inspected transport | Device currently being examined |
| Active transport | Device owned by the current session |
| Requested profile | Latest validated configuration selected by the user |
| Effective profile | Configuration currently delivering media |
| Pending configuration | Accepted changes waiting for application |
| Source health | Evidence about Android media delivery |
| Output availability | Evidence about registered Linux outputs |
| Receiver verification | Evidence from independent media consumption |

No single `busy` flag may control all interface interactivity.

### Operation revisions

At minimum, maintain separate revisions for:

- Device inventory.
- Selected transport.
- Capability probe.
- Pairing operation.
- Capture session.
- Video configuration epoch.
- Live composition.
- Settings updates.
- Preview visibility.
- Local receiver test.

An asynchronous result with a stale revision cannot overwrite current state.

This prevents:

- Probe results appearing under a different phone.
- A delayed connection changing an active session.
- A canceled pairing operation selecting a device.
- A stopped preview displaying a queued frame.
- An old settings acknowledgment overwriting a newer choice.

## 6.6 Threading and asynchronous behavior

The GTK main thread owns all widgets.

It must never synchronously perform:

- ADB discovery.
- Connection attempts.
- Pairing commands.
- Dependency probes.
- Camera startup.
- Decoder initialization.
- GPU synchronization waits.
- PipeWire graph negotiation.
- Diagnostic export writes.
- Blocking subprocess teardown.

Use asynchronous workers, structured messages and immutable or revisioned snapshots.

Recommended update budgets:

| Information | Update policy |
|---|---|
| Capture state changes | Event-driven, immediate |
| Device inventory | Event-driven, coalesced |
| Audio meter | 20–30 Hz while visible |
| Preview frames | GTK frame clock and available source cadence |
| Diagnostics counters | 2–5 Hz |
| Diagnostics log | Batched, approximately 5 Hz |
| Background discovery fallback | Approximately 5 seconds |

Do not rebuild complete device lists or source dropdowns on every state refresh.

An open dropdown owns its provisional selection. Background updates must preserve the user's active highlight until acceptance or cancellation.

## 6.7 Media architecture

```text
Android phone
    |
    |  Authorized, selected ADB transport
    v
Managed scrcpy capture integration
    |
    +-------------------------------+
    |                               |
Encoded video                    Phone PCM
    |                               |
    v                               v
Hardware / software decoder       Audio conversion
    |                               |
    v                               +----> Input peak meter
Decoded source frame                |
    |                               v
    v                           Output mute gate
Shared video presentation           |
    |                               v
    |                           PipeWire microphone
    |
    +----------------------------+
    |                            |
    v                            v
Preview composition          Output composition
Preview scaler               Output scaler
    |                            |
    v                            +----> PipeWire camera
GTK preview                      |
                                 +----> Optional V4L2
```

The preview and output consumers share:

- Validated source frames.
- Source configuration epoch.
- Normalized transformation.
- Presentation schedule.
- Session health.

They retain independent rendering allocations and scaling filters.

## 6.8 GPU preview integration

### Preferred presentation path

```text
Decoded source surface
        |
        v
DMA-BUF export or compatible GPU resource
        |
        v
Vulkan / EGL composition
        |
        v
GTK-compatible preview texture
        |
        v
GtkWidget snapshot
```

Implementation options include:

- A custom `GtkWidget` implementing `snapshot`.
- Imported DMA-BUF textures through `GdkDmabufTextureBuilder` when format and modifier support are compatible.
- OpenGL textures integrated through an appropriate shared-context GTK path.
- A `GtkGLArea` implementation using an established GL/EGL context arrangement.

The renderer must not depend on embedding an X11 child window.

The same preview widget contract must work under Wayland and X11.

### Renderer selection

Preferred capability order:

1. Compatible Vulkan composition with hardware-decoded surfaces.
2. Compatible OpenGL/EGL composition with hardware-decoded surfaces.
3. GPU rendering through an explicit compatible copy or upload.
4. Implemented software fallback with a clear diagnostic reason.

Probe actual format, modifier and synchronization support before claiming a direct DMA-BUF path.

Hardware decode availability does not establish successful DMA-BUF import.

The absence of CPU copying must only be reported when explicit instrumentation confirms it.

### Synchronization

- Treat imported buffers as externally owned resources.
- Preserve buffer lifetime until every consumer has released its reference.
- Respect applicable explicit or implicit synchronization.
- Never reuse a producer buffer while GTK or a GPU submission still references it.
- Avoid waiting for GPU completion on the GTK main thread.
- Drop obsolete preview work when a newer eligible frame is ready.
- Never let the preview queue block output publication.

### Rendering quality

- Preserve output aspect ratio.
- Respect source color metadata where available.
- Use the effective orientation, rotation and mirror transforms.
- Apply high-quality filtering in the selected shader path.
- Avoid repeatedly resampling an already reduced preview image.
- Keep UI overlays outside the published image.

The outgoing camera must never contain the zoom HUD, placeholder labels, cursor or GTK controls.

## 6.9 Stop, Hide and stale-frame prevention

This is a mandatory privacy and rendering contract.

Each preview frame carries:

```text
session_generation
video_epoch
composition_revision
preview_visibility_generation
frame_sequence
```

A frame can become visible only when all relevant identities match current state.

### On Stop

1. Invalidate the active preview generation immediately.
2. Replace the visible preview texture with an opaque black placeholder.
3. Clear queued preview frames.
4. Gate outgoing microphone audio to silence.
5. Switch owned video publication to neutral output.
6. Begin bounded teardown of the selected capture client.
7. Release media resources after outstanding references complete.
8. Mark Capture Stopped after teardown completes.

The previous private image must not remain visible while teardown runs.

### On Hide preview

1. Invalidate pending preview work.
2. Release presentation references when safe.
3. Display the opaque placeholder.
4. Stop the preview consumer's rendering work.
5. Preserve the capture session, output composition and audio.
6. Preserve zoom and pan values.

### On Show preview

1. Allocate or reactivate the preview consumer.
2. Request the current validated frame for the active epoch.
3. Recompose it using the current settings.
4. Present only when a valid current-session texture is available.

For a static phone screen, a current validated source-frame reference may be recomposed without waiting for a new Android content update.

### On rotation or resolution change

- Increment the video configuration epoch.
- Reject old-format preview submissions.
- Present neutral output until an eligible new frame exists.
- Switch atomically to the new composition.
- Avoid visibly cycling through old and new source shapes.

### On output shutdown

Where output devices remain open, deliver neutral video and silence before releasing application-owned producers.

TuxDroid can control its own published buffers. A third-party receiver may retain a previously consumed frame independently, which remains outside the application's control.

## 6.10 PipeWire real-time requirements

- PipeWire real-time processing must not call GTK.
- Avoid synchronous logging inside process callbacks.
- Avoid ordinary blocking locks on the real-time path.
- Use bounded, preallocated transfer queues where appropriate.
- Keep media buffers independent of UI widget lifetime.
- Publish silence on missing audio data.
- Report underruns and dropped frames through counters.
- Avoid unbounded queue growth.
- Preserve an independent producer lifecycle for the virtual camera and microphone.

A paused or disconnected receiving app must never cause unchecked memory growth.

## 6.11 Accessibility and AT-SPI contract

### Accessible names

Every control needs a meaningful accessible name.

Examples:

| Visible control | Accessible name |
|---|---|
| Device selector | Android capture device |
| Video source | Video source |
| Camera selector | Phone camera and physical lens |
| Output rotation | Output rotation clockwise |
| Zoom HUD | Output zoom, 1.00 times |
| Preview | Live output preview |
| Copy beside camera | Copy virtual camera name |
| Copy beside microphone | Copy virtual microphone name |
| Audio meter | Phone microphone input level |
| Mute output | Mute virtual microphone output |
| Pairing code | Six-digit Android pairing code |
| QR code | Wireless debugging pairing QR code |
| Primary action | Current exact action caption |

Associate field labels with their controls through GTK label-widget relationships and accessible relations.

### Accessible status

Expose complete status phrases:

```text
ADB connected.
Capture stopped.
Virtual camera available.
Virtual microphone off.
```

Decorative status dots should not be separately announced.

### Announcements

Announce meaningful changes such as:

- Device authorized.
- Pairing successful.
- Capture started.
- Capture stopped.
- Microphone muted.
- Connection lost.
- Reconnect attempt.
- Capture failed.

Do not announce:

- Every frame.
- Every meter change.
- Every discovery poll.
- Every diagnostics counter.
- Every second of the QR expiry countdown.

### Keyboard focus

- Initial focus reaches the active page's most relevant control.
- Page changes restore the last valid focus within that page.
- Tab order follows the visible spatial hierarchy.
- Disabled and hidden fields are skipped.
- Opening a disclosure focuses predictably.
- Closing a popover restores focus to its invoking control.
- Dynamic row updates preserve focused device identity.
- Focused controls scroll into view.
- Destructive or privacy-sensitive actions require explicit activation.

Custom-rendered preview gestures have complete keyboard alternatives.

## 6.12 DPI and layout verification

### Display test matrix

| Environment | Required cases |
|---|---|
| Wayland | GNOME, KDE Plasma and a representative wlroots environment |
| X11 | Representative Xorg desktop |
| Logical scale | 100%, 125%, 150%, 175%, 200% |
| Large scale | 250% where supported |
| Desktop text scale | 100%, 125%, 150%, 200% |
| Client size | 800 × 540 |
| Client size | 960 × 640 |
| Client size | 1040 × 700 |
| Client size | 1280 × 800 |
| Client size | 1920 × 1080 |
| Appearance | System, Light, Dark |
| Accessibility | High-contrast dark and light |

Include mixed-DPI monitor transfers during active capture.

### Pass criteria

- No outer tab border disappears.
- No rightmost dropdown arrow is clipped.
- No controls overlap.
- No operational message ends mid-word.
- No status value disappears.
- No horizontal scrolling is required for ordinary Capture settings.
- Every inspector field remains keyboard reachable.
- The primary action remains visible and operable.
- Long device names retain an accessible full value.
- Preview aspect ratio remains stable.
- Moving a window between monitors does not alter the outgoing crop.
- Theme changes do not restart rendering or media unnecessarily.
- High contrast maintains visible selection and focus.
- No old video frame reappears after Stop.

Test long Unicode device names, duplicate model names, IPv6 addresses, translated labels and right-to-left interface layouts.

---

# 7. State copy and edge-case matrix

## 7.1 Canonical session states

The controller should model capture as an explicit lifecycle.

```text
                           +---------+
                           | Stopped |
                           +---------+
                                |
                           Select device
                                |
                                v
                           +---------+
                           | Probing |
                           +---------+
                            |       |
                        Cancel    Success
                            |       |
                            v       v
                         Stopped  Ready
                                    |
                              Start capture
                                    |
                                    v
                               Starting
                               /      \
                          Cancel      Valid media
                             |            |
                             v            v
                          Stopping     Running
                             ^          /    \
                             |     Restart   Connection lost
                             |        |            |
                             |        v            v
                             |   Reconfiguring  Reconnecting
                             |        |            |
                             |        +-----+------+
                             |              |
                             +---- Stop ----+
                                      |
                                      v
                                   Stopped
```

Failures transition into an explicit recoverable failure state after required cleanup.

Discovery, pairing and local receiver testing operate alongside the session lifecycle.

## 7.2 Global status vocabulary

Use exactly these short labels wherever applicable.

### ADB

| Value | Tone | Evidence |
|---|---|---|
| Unselected | Neutral | No selected transport |
| Checking | Pending | Resolving transport state |
| Connected | Ready | Selected transport authorized |
| Unauthorized | Attention | Android authorization outstanding |
| Offline | Failure | Selected ADB transport reports offline |
| Disconnected | Attention or Failure | Selected transport disappeared |
| Unsupported | Attention | Transport itself is unsupported |
| Conflict | Failure | ADB compatibility conflict |
| Unavailable | Attention | Compatible ADB unavailable |
| Unknown | Attention | State cannot be determined |

A source capability failure must not replace an otherwise valid ADB Connected state.

### Capture

| Value | Tone |
|---|---|
| Stopped | Neutral |
| Checking | Pending |
| Starting | Pending |
| Live | Ready |
| Waiting | Attention |
| Restarting | Pending |
| Reconnecting | Attention |
| Stopping | Pending |
| Failed | Failure |
| Unsupported | Attention |

### Camera

This group reflects the primary virtual camera output.

| Value | Tone |
|---|---|
| Checking | Pending |
| Available | Ready |
| Starting | Pending |
| Unavailable | Attention |
| Failed | Failure |
| Off | Neutral |

Optional V4L2 health is shown separately in Outputs and Diagnostics.

### Mic

| Value | Tone | Evidence |
|---|---|---|
| Off | Neutral | Audio source disabled |
| Available | Ready | Requested microphone output exists while stopped |
| Checking | Pending | Audio capability check in progress |
| Starting | Pending | Phone audio initialization in progress |
| Waiting | Attention | Audio expected but valid PCM has not arrived |
| Receiving | Ready | Valid phone PCM exists and no output consumer currently requests it |
| Forwarding | Ready | Valid phone PCM submitted to the effective output path |
| Muted | Attention | The outgoing audio gate intentionally publishes silence |
| Unavailable | Attention | Requested microphone capability or output unavailable |
| Failed | Failure | Active microphone capture or publication failed |

When Audio is Off, the global microphone status remains gray Off. Output registration information remains visible in Outputs and Settings.

## 7.3 Launch and readiness

| Condition | Primary action | User-facing message |
|---|---|---|
| Application starting | Start capture, disabled | Checking capture services… |
| Dependencies being inspected | Start capture, disabled | Checking Android capture tools… |
| No selected device | Start capture, disabled | Select a device or connect a phone. |
| No authorized device | Start capture, disabled | Connect an authorized Android device. |
| Sole eligible USB phone detected | Cancel probe | Checking the phone's capture capabilities… |
| Camera probe pending | Cancel probe | Checking available cameras… |
| Screen probe pending | Cancel probe | Checking available displays… |
| Probe canceled | Start capture, disabled until rechecked | Capability check canceled. |
| Probe succeeded | Start capture | Ready to start. |
| Probe failed | Start capture, disabled | Could not inspect this device. Check its connection. |
| Required virtual camera unavailable | Start capture, disabled | The virtual camera is unavailable. Check Outputs. |
| Selected camera unsupported | Start capture, disabled | Camera capture is unavailable on this device. |
| Selected screen unsupported | Start capture, disabled | Screen capture is unavailable on this device. |
| Audio requested but unsupported | Start capture, disabled | Phone microphone capture is unavailable. Select Off or check audio setup. |
| Invalid profile | Start capture, disabled | Correct the highlighted source settings. |

## 7.4 USB and transport failures

| Condition | Status | Exact message | Recovery |
|---|---|---|---|
| USB unauthorized | ADB Unauthorized | Unlock your phone and allow USB debugging. | USB setup |
| USB offline | ADB Offline | The phone is offline. Check the USB connection. | Check again |
| USB permission denied | ADB Unavailable | Linux cannot access this USB device. | USB access help |
| Phone disconnected while idle | ADB Disconnected | The selected device was disconnected. | Refresh |
| Phone disconnected during capture | Capture Failed | The selected phone disconnected. Capture stopped. | Reconnect |
| Authorization revoked | ADB Unauthorized | Debugging authorization was removed. Approve it again on your phone. | Check again |
| Same phone on USB and Wi-Fi | ADB Connected | Both USB and Wi-Fi are available. The selected connection is unchanged. | Select transport |
| More than one authorized device | ADB Unselected | Choose the device and connection to use. | Device selector |
| Source unavailable on authorized transport | Capture Unsupported | This device does not support the selected video source. | Change source |
| ADB version conflict | ADB Conflict | The selected ADB client is incompatible with the running server. | Select ADB |

## 7.5 Wireless pairing and connection

| Condition | Row action | Exact message |
|---|---|---|
| Discovery starting | Refresh | Searching for wireless devices… |
| No services found | Pair with QR | No wireless phones found. |
| Discovery unavailable | Manual address:port | Wireless discovery is unavailable. Enter the phone's address manually. |
| Previously paired phone discovered | Connect | Ready to connect. |
| Connection starting | Cancel | Connecting to the phone… |
| Pairing required | Pair with code | This phone needs to be paired with this computer. |
| Waiting for pairing announcement | Cancel | Open Pair device with pairing code on your phone. |
| Incomplete code | Pair & Connect, disabled | Enter all six digits. |
| Malformed code | Pair & Connect, disabled | Use a six-digit pairing code. |
| Pair operation active | Cancel | Pairing with the phone… |
| Pair operation rejected | Try again | Pairing failed. Check the current code on your phone. |
| Pairing service expired | Try again | The pairing session expired. Open a new code on your phone. |
| QR generated | Cancel | Scan this QR code from Wireless debugging. |
| QR detected | Cancel | Phone detected. Completing pairing… |
| QR expired | Generate new QR | This QR code expired. Generate a new one to continue. |
| QR unavailable | Use pairing code | QR pairing is unavailable with the current discovery setup. |
| Pair successful | Cancel | Paired successfully. Connecting… |
| Connection endpoint pending | Cancel | Paired successfully. Waiting for the connection address… |
| Endpoint ambiguity | Choose | Choose the connection endpoint for this phone. |
| Connect port unavailable after pairing | Enter connection address | Pairing succeeded. Enter the connection address shown on your phone. |
| Connection refused | Retry | The phone refused the connection. Check Wireless debugging. |
| Network unreachable | Retry | The phone could not be reached on this network. |
| Connect timeout | Retry | The connection timed out. Check the phone's address and network. |
| Successful connection | Selected | Connected to the selected phone. |
| Pair canceled | Pair & Connect | Pairing canceled. |
| Connection canceled | Connect | Connection canceled. |
| Invalid manual port | Connect, disabled | Enter an address and a port between 1 and 65535. |

Canceling after a successful pairing operation does not misrepresent Android's existing trust relationship.

Use:

> Pairing succeeded. Connection canceled.

## 7.6 Capture lifecycle

| Condition | Capture status | Primary action | Exact message |
|---|---|---|---|
| Start accepted | Starting | Cancel start | Starting capture… |
| Opening phone camera | Starting | Cancel start | Opening the selected phone camera… |
| Opening phone display | Starting | Cancel start | Opening the selected phone display… |
| Waiting for media | Starting | Cancel start | Waiting for the first valid source frame… |
| Waiting for requested audio | Starting | Cancel start | Waiting for phone microphone audio… |
| Source healthy | Live | Stop capture | Capture is live. |
| Static screen remains healthy | Live | Stop capture | Screen connected. No new content updates. |
| Source health temporarily uncertain | Waiting | Stop capture | Waiting for new source data… |
| Live transform accepted | Live | Stop capture | Output updated. |
| Source restart pending | Restarting | Stop capture | Applying source changes… |
| Source restart active | Restarting | Stop capture | Restarting the source to apply changes… |
| Orientation update | Restarting | Stop capture | Updating screen orientation… |
| Restart succeeded | Live | Stop capture | Source settings applied. |
| Restart failed | Failed | Start capture when valid | The requested source settings could not be applied. |
| Start canceled | Stopping | Stopping… | Canceling capture startup… |
| Stop requested | Stopping | Stopping… | Stopping capture… |
| Stop complete | Stopped | Start capture | Capture stopped. |
| Close requested | Stopping | Closing… | Closing capture services… |

### Source health rules

Capture becomes Live only after receiving valid current-session media.

A running process alone does not establish source health.

For camera capture, use actual frame progress and independent transport and decoder health.

For screen capture, an unchanged screen may produce no new content frames. Continue reporting Live when transport and source health evidence remain valid.

Never declare a static screen failed solely because its last content update is old.

A proposed initial startup deadline is 15 seconds, with an immediate cancellation path and separate diagnostic reasons for camera, screen, decoder and required-audio failures.

## 7.7 Reconnect behavior

| Condition | Primary action | Exact message |
|---|---|---|
| Connection lost, reconnect disabled | Start capture when available | Connection lost. Capture stopped. |
| Attempt 1 | Cancel reconnect | Reconnecting to the same device over USB… Attempt 1 of 3. |
| Attempt 2 | Cancel reconnect | Reconnecting to the same device over USB… Attempt 2 of 3. |
| Attempt 3 | Cancel reconnect | Reconnecting to the same device over USB… Attempt 3 of 3. |
| Wireless reconnect | Cancel reconnect | Reconnecting to the same phone over Wi-Fi… Attempt 1 of 3. |
| Authorization needed | Start capture, disabled | Reconnection requires authorization on your phone. |
| Different transport appears | Cancel reconnect | Waiting for the original connection. |
| Device recovered | Stop capture | Connection restored. Capture resumed. |
| Retry limit reached | Start capture when available | Could not reconnect after three attempts. |
| User canceled reconnect | Start capture when available | Reconnection canceled. Capture stopped. |

While reconnecting, outgoing video remains neutral and microphone output remains silent.

## 7.8 Preview and transformation states

| Condition | Preview text or action | Behavior |
|---|---|---|
| No phone | Choose a device and start capture. | Black canvas |
| Ready | Start capture to show the preview. | Black canvas |
| Starting | Waiting for the first source frame… | Black canvas |
| Live | Hide preview | Real current frame |
| Hidden | Show preview | Release preview rendering resources |
| Minimized | None | Suspend preview rendering |
| Another page | None | Suspend preview rendering |
| Reconfiguring | Applying source changes… | Neutral canvas until valid frame |
| GPU preview failed | Preview unavailable. | Offer Retry preview |
| Preview recovered | Hide preview | Resume current validated frame |
| Zoom reset | 1.00× | Center image |
| Maximum zoom reached | 8.00× | Clamp additional zoom input |
| Pan constrained | Existing zoom value | Clamp within valid content bounds |

No preview failure can independently terminate a healthy publication pipeline.

## 7.9 PipeWire and V4L2 states

| Condition | Status | Exact message | Recovery |
|---|---|---|---|
| PipeWire initializing | Checking | Checking PipeWire outputs… | Wait |
| PipeWire available | Available | Virtual outputs are available. | None |
| PipeWire unavailable | Unavailable | Could not connect to PipeWire. | Check again |
| Graph permission denied | Unavailable | PipeWire denied access to the requested output. | View details |
| Camera node missing | Unavailable | The virtual camera could not be published. | Check Outputs |
| Camera registered, idle | Available | Virtual camera available. | Start capture |
| No receiver connected | Available | No receiving application is connected. | Test input |
| Receiver format negotiated | Available | Camera output is active. | View diagnostics |
| Primary output lost during capture | Failed | The virtual camera output was lost. | Check Outputs |
| Compatibility disabled | Off | Compatibility output is off. | Enable in Settings |
| Loopback module unavailable | Unavailable | The v4l2loopback module is unavailable. | Setup instructions |
| Loopback module unloaded | Unavailable | The v4l2loopback module is not loaded. | Copy modprobe command |
| V4L2 permission failure | Unavailable | Linux denied access to the selected video device. | View details |
| V4L2 device busy | Unavailable | The compatibility camera is in use. | Select device |
| V4L2 write failure | Failed | Compatibility output stopped. PipeWire capture continues. | Retry output |

When the primary camera output is mandatory and fails, terminate the affected capture session after safely gating media.

The optional compatibility output has its own independent failure state.

## 7.10 Audio states

| Condition | Mic status | Exact message |
|---|---|---|
| Audio source disabled | Off | Phone microphone capture is off. |
| Microphone node ready | Available | Virtual microphone available. |
| Starting audio | Starting | Starting the phone microphone… |
| Phone PCM pending | Waiting | Waiting for microphone audio… |
| Incoming PCM, no consumer | Receiving | Phone microphone audio is available. |
| Active output delivery | Forwarding | Phone microphone audio is being forwarded. |
| Output muted | Muted | Microphone output muted. Phone capture continues. |
| Output unmuted | Forwarding or Receiving | Microphone output unmuted. |
| Phone permission denied | Failed | The phone denied microphone access. |
| Phone audio unsupported | Unavailable | Phone microphone capture is unsupported on this device. |
| PipeWire microphone unavailable | Unavailable | The virtual microphone is unavailable. |
| Expected PCM stops | Failed | Phone microphone audio stopped unexpectedly. |
| Source unwinding | Off or Stopping | Stopping phone microphone capture… |

When Audio is explicitly requested and the required microphone cannot start, fail validation or the startup attempt.

Never silently change the selected audio source to Off.

An action may offer:

```text
[ Continue with audio off ]    [ Check audio setup ]
```

Continuing without audio requires the user's explicit choice.

## 7.11 Local receiver test states

| Condition | Test action | Exact copy |
|---|---|---|
| No active capture | Test input, disabled | Start capture before testing input. |
| Ready | Test input | Not checked |
| Test active | Cancel test | Testing local inputs… |
| Video received | Test again | Video received locally. |
| Audio received | Test again | Audio received locally. |
| Both received | Test again | Video and audio received locally. |
| Microphone intentionally muted | Test again | Video received. Microphone output is muted. |
| Video cannot open | Retry | The local test could not open the virtual camera. |
| Camera busy | Retry | Another application may be using the camera exclusively. |
| Audio cannot open | Retry | The local test could not open the virtual microphone. |
| No valid media | Retry | The local test did not receive valid media. |
| Permission unavailable | View details | The local test does not have permission to access this input. |
| Canceled | Test input | Local test canceled. |
| Session changed | Test input | Test results reset after the configuration changed. |

Never terminate another application's process to make a test pass.

## 7.12 Settings and persistence states

| Condition | User-facing copy |
|---|---|
| Profile edited while idle | Profile saved. |
| Profile write pending | Saving profile… |
| Profile invalid | Correct the highlighted settings. |
| Profile persistence failure | Settings could not be saved. |
| Live transform accepted | Output updated. |
| Live scaler accepted | Scaling filter applied. |
| Pending presentation change | Applies on the next start. |
| Dependency edit | Changes have not been applied. |
| Dependency validation active | Validating capture tools… |
| Dependency validation failed | The selected capture tools are incompatible. |
| Managed client missing required features | The selected client lacks the required capture interface. |
| Prior configuration restored | Previous settings restored. |
| Operation queue unavailable | The operation could not be queued. Try again. |
| Copy completed | Copied to clipboard. |
| Export completed | Redacted diagnostics exported. |
| Export failed | Could not save diagnostics. Check the destination. |

---

# 8. Implementation acceptance criteria

## 8.1 Required connection journeys

| Test | Expected result |
|---|---|
| Launch with no phone | Capture opens, media remains stopped and connection actions are visible |
| Launch with one authorized USB phone | The transport is selected, source capabilities are inspected and Start becomes available |
| Plug in a second authorized phone | Existing selection remains stable |
| Connect the same phone over USB and Wi-Fi | Two distinct transport entries remain visible |
| Connect a previously paired wireless phone | One Connect action establishes and selects the eligible transport |
| Pair using a code | Enter code, submit once, then observe automatic connection and selection |
| Pair using QR | Scan the displayed QR and observe automatic connection |
| Pair with different pairing and connection ports | The correct individual ports are used |
| Pairing succeeds and connection service is delayed | Pairing success is retained while the connection service is resolved |
| Discovery unavailable | Manual connection remains functional |
| Multiple plausible connection endpoints | The application requests an explicit choice |
| Cancel pairing | No delayed callback can initiate a connection or change selection |
| ADB server conflict | The existing server remains intact |

## 8.2 Required capture journeys

| Test | Expected result |
|---|---|
| Start camera | Live appears after valid source media |
| Start screen | Variable content cadence is handled correctly |
| Static phone screen | Capture remains Live while source health is valid |
| Cancel startup | The application returns to stopped state |
| Cancel probe | The operation ends without starting media |
| Cancel reconnect | All remaining retries are canceled |
| Change physical lens | Exactly one controlled restart occurs |
| Change framing | Output updates without restarting capture |
| Rotate output in camera mode | The same visible control applies live rotation |
| Rotate output in screen mode | The same visible control applies live rotation |
| Select supported Pixel physical lens | The requested physical camera is used |
| Select unavailable previously saved lens | An explicit selection problem appears |
| Hide preview | Video and microphone publication continue |
| Switch tabs | The media session remains active |
| Minimize | Publication continues |
| Stop with queued frames | No stale frame reappears |
| Close during startup | Bounded asynchronous teardown completes |

## 8.3 Required live rendering journeys

- Scroll zoom remains cursor-anchored across the entire 1.00×–8.00× range.
- Dragging an unzoomed full image initiates zoom.
- Dragging an already cropped image pans it.
- Double-click resets zoom and pan.
- No transform exposes invalid source pixels.
- Preview and output preserve the same framing.
- Changing preview scaling leaves output scaling unchanged.
- Changing output scaling leaves preview scaling unchanged.
- All four scaling filters work in the supported GPU paths.
- Moving between differently scaled monitors leaves output composition unchanged.
- Changing GTK appearance does not invalidate media unnecessarily.
- Reconfiguration never presents a frame from an obsolete source epoch.

## 8.4 Required audio journeys

- Audio Off never opens the phone microphone.
- Selecting Phone microphone starts the requested audio path.
- Real input samples update the meter.
- Muting immediately gates published microphone output.
- The meter continues responding while output is muted.
- Unmuting does not restart the phone camera.
- Muting remains effective through reconnects.
- Unavailable required audio produces explicit failure.
- Digital silence is distinguishable from missing PCM.
- No fallback selects a local physical microphone.
- Stopping capture publishes silence and releases phone audio resources.

## 8.5 Required accessibility journeys

- Complete ordinary USB capture using only the keyboard.
- Complete six-digit wireless pairing using only the keyboard.
- Select an output scaling filter without triggering other settings.
- Reach Cancel during every cancellable operation.
- Reach Stop from every page.
- Navigate the entire inspector without pointer input.
- Access the full selected transport identity with a screen reader.
- Distinguish Off, Stopped, Waiting and Failed without color.
- Complete operation at enlarged text sizes without losing controls.
- Use both high-contrast variants without disappearing focus indicators.

## 8.6 Release-blocking invariants

The following behaviors are release blockers.

| ID | Invariant |
|---|---|
| INV-01 | Capture never starts automatically at launch. |
| INV-02 | Device connection never starts a new capture session. |
| INV-03 | A shared ADB server is never automatically killed or restarted. |
| INV-04 | Android authorization is never bypassed. |
| INV-05 | USB and Wi-Fi identities remain distinct. |
| INV-06 | No credentials appear in logs, persistent preferences or diagnostic exports. |
| INV-07 | Starting, probing and reconnecting always provide cancellation. |
| INV-08 | A live session always provides a reachable Stop action. |
| INV-09 | Preview suspension never interrupts output publication. |
| INV-10 | Stopping cannot reveal previously queued private frames. |
| INV-11 | Output availability, source health and receiver verification remain independent. |
| INV-12 | Audio requested by the user is never silently disabled. |
| INV-13 | A muted microphone is never automatically unmuted by recovery. |
| INV-14 | Scaling settings remain independent. |
| INV-15 | No ordinary idle state is presented as an error. |
| INV-16 | Privileged Linux setup commands are never silently executed. |
| INV-17 | Unsupported hardware capabilities are never presented as working features. |
| INV-18 | A delayed operation cannot replace or restart a canceled session. |
| INV-19 | No unrelated application or media device is taken over automatically. |
| INV-20 | Important guidance remains readable without truncated sentences. |

---

# 9. Recommended implementation order

| Phase | Deliverable | Completion gate |
|---|---|---|
| 1 | GTK4 shell, theme tokens, responsive navigation and primary action | All pages keyboard accessible at supported sizes |
| 2 | Shared device model, USB tracking and authorization | Exact transport identity and stable selection |
| 3 | Unified wireless discovery and connection | One-click Connect, inline code pairing and QR pairing |
| 4 | Capture controller and capability-backed source inspector | Explicit lifecycle, cancellation and validated profiles |
| 5 | PipeWire camera and microphone | Independent virtual node state and valid media publication |
| 6 | GPU preview and shared composition | Live zoom, pan, rotation, mirror and independent filters |
| 7 | Audio meter and mute | Privacy-preserving audio behavior across all session transitions |
| 8 | Optional v4l2loopback | Explicit compatibility setup and independently observed status |
| 9 | Local receiver test and Diagnostics | Verified media reception and redacted export |
| 10 | Accessibility, mixed-DPI, failure and recovery validation | All release-blocking invariants pass |

---

## Final design summary

TuxDroid Capture retains the original application's compact five-page desktop workspace while making its most frequent tasks substantially simpler.

The normal workflow becomes:

```text
Choose phone  →  Choose camera or screen  →  Start capture
```

Previously paired wireless workflow:

```text
Connect  →  Start capture
```

New wireless phone workflow:

```text
Pair with QR  →  Scan on phone  →  Start capture
```

Or:

```text
Enter six-digit code  →  Pair & Connect  →  Start capture
```

The interface has one owner for each major responsibility.

| Responsibility | Authoritative location |
|---|---|
| Device connection | Shared device chooser and Devices |
| Camera and screen configuration | Capture inspector |
| Digital zoom and pan | Preview HUD |
| Rotation, framing and mirror | Capture inspector |
| Audio source, signal and mute | Capture audio section |
| Virtual output availability | Outputs strip |
| Scaling and pacing | Settings → Video |
| Linux output compatibility | Settings → Outputs |
| Dependency management | Settings → Dependencies |
| Recovery preferences | Settings → Session |
| Technical evidence | Diagnostics |
| Session lifecycle | Persistent primary action |

The resulting application should feel like a native, focused Linux multimedia instrument, with the visual restraint of WinDroid Capture and substantially less connection friction. Every visible state should correspond to an observed capability, an explicit user preference or a clearly identified operation in progress.
