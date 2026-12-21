# Visual Identity & Vector Branding

**Selected Identity:** **Option B — Tux Droid**

TuxDroid Capture's official visual identity fuses an Android emerald dome and antennae with a minimalist penguin tuxedo, golden-amber beak, and a mathematically symmetric six-blade cobalt camera aperture.

Every brand asset is **100% pure-vector SVG** with outlined `<path>` typography—**zero embedded raster images, zero filters, zero scripts, and zero external font dependencies**.

---

## Integrated application assets

| Integration point | File / behavior |
|---|---|
| **Desktop application icon** | [`data/icons/hicolor/scalable/apps/io.github.wellivea1.TuxDroidCapture.svg`](../data/icons/hicolor/scalable/apps/io.github.wellivea1.TuxDroidCapture.svg) |
| **Symbolic UI / tray icon** | [`data/icons/hicolor/symbolic/apps/io.github.wellivea1.TuxDroidCapture-symbolic.svg`](../data/icons/hicolor/symbolic/apps/io.github.wellivea1.TuxDroidCapture-symbolic.svg) |
| **Desktop launcher & AppStream** | [`data/io.github.wellivea1.TuxDroidCapture.desktop`](../data/io.github.wellivea1.TuxDroidCapture.desktop) &amp; [`data/io.github.wellivea1.TuxDroidCapture.metainfo.xml`](../data/io.github.wellivea1.TuxDroidCapture.metainfo.xml) |
| **GTK4 window &amp; dialog icon** | Registered at startup (including uninstalled builds) via `GtkIconTheme` + `gtk_window_set_default_icon_name()` |
| **Stopped preview &amp; virtual camera slate** | Displayed in the stopped **Output preview** placeholder and rendered in Cairo onto the PipeWire stopped/reconfiguring privacy slate (`src/render/slate.c`) |
| **Adaptive README hero banner** | [`docs/branding/b-tux-droid/banner-dark.svg`](branding/b-tux-droid/banner-dark.svg) &amp; [`banner-light.svg`](branding/b-tux-droid/banner-light.svg) |

---

## Selected identity — Option B · Tux Droid

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="branding/b-tux-droid/banner-dark.svg">
    <img src="branding/b-tux-droid/banner-light.svg" alt="Tux Droid banner" width="900">
  </picture>
</p>

| Dark (`128px`) | Light (`128px`) | Symbolic (`16px` shown at `48px`) |
|:---:|:---:|:---:|
| <img src="branding/b-tux-droid/icon-dark.svg" alt="Tux Droid dark icon" width="96"> | <img src="branding/b-tux-droid/icon-light.svg" alt="Tux Droid light icon" width="96"> | <img src="branding/b-tux-droid/icon-symbolic.svg" alt="Tux Droid symbolic icon" width="48"> |

---

## Design exploration archive (all four options)

<p align="center">
  <a href="branding/comparison.svg">
    <img src="branding/comparison.svg" alt="Side-by-side pure-vector comparison of four TuxDroid Capture branding options: Tux Lens, Tux Droid (Selected), Patchbay, and Studio Cut" width="100%">
  </a>
  <br>
  <sub><a href="branding/comparison.svg">Open full-size vector comparison sheet (1920 × 1384 SVG)</a></sub>
</p>

| Option | Identity | Concept | Status | Asset folder |
|---|---|---|---|---|
| **A** | **Tux Lens** | Geometric penguin profile inside a smartphone frame whose camera-lens eye projects a cobalt capture beam above an amber beak. | Alternative | [`docs/branding/a-tux-lens/`](branding/a-tux-lens/) |
| **B** | **Tux Droid** | Android emerald dome &amp; antennae fused with a minimalist penguin tuxedo and a 6-blade cobalt camera aperture. | **Selected** | [`docs/branding/b-tux-droid/`](branding/b-tux-droid/) |
| **C** | **Patchbay** | One signal bus branching symmetrically toward an air-gapped video rectangle and audio circle. | Alternative | [`docs/branding/c-patchbay/`](branding/c-patchbay/) |
| **D** | **Studio Cut** | Swiss modernist straight-spine **D** with a negative-space **T** cutout and detached cobalt recording tally bar. | Alternative | [`docs/branding/d-studio-cut/`](branding/d-studio-cut/) |

<details>
<summary><strong>Preview archived alternatives (A, C, D)</strong></summary>

### Option A — Tux Lens

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="branding/a-tux-lens/banner-dark.svg">
    <img src="branding/a-tux-lens/banner-light.svg" alt="Tux Lens banner" width="840">
  </picture>
</p>

| Dark (`128px`) | Light (`128px`) | Symbolic (`16px`) |
|:---:|:---:|:---:|
| <img src="branding/a-tux-lens/icon-dark.svg" alt="Tux Lens dark icon" width="80"> | <img src="branding/a-tux-lens/icon-light.svg" alt="Tux Lens light icon" width="80"> | <img src="branding/a-tux-lens/icon-symbolic.svg" alt="Tux Lens symbolic icon" width="48"> |

### Option C — Patchbay

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="branding/c-patchbay/banner-dark.svg">
    <img src="branding/c-patchbay/banner-light.svg" alt="Patchbay banner" width="840">
  </picture>
</p>

| Dark (`128px`) | Light (`128px`) | Symbolic (`16px`) |
|:---:|:---:|:---:|
| <img src="branding/c-patchbay/icon-dark.svg" alt="Patchbay dark icon" width="80"> | <img src="branding/c-patchbay/icon-light.svg" alt="Patchbay light icon" width="80"> | <img src="branding/c-patchbay/icon-symbolic.svg" alt="Patchbay symbolic icon" width="48"> |

### Option D — Studio Cut

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="branding/d-studio-cut/banner-dark.svg">
    <img src="branding/d-studio-cut/banner-light.svg" alt="Studio Cut banner" width="840">
  </picture>
</p>

| Dark (`128px`) | Light (`128px`) | Symbolic (`16px`) |
|:---:|:---:|:---:|
| <img src="branding/d-studio-cut/icon-dark.svg" alt="Studio Cut dark icon" width="80"> | <img src="branding/d-studio-cut/icon-light.svg" alt="Studio Cut light icon" width="80"> | <img src="branding/d-studio-cut/icon-symbolic.svg" alt="Studio Cut symbolic icon" width="48"> |

</details>

---

[Back to README](../README.md)
