# Visual Identity & Vector Branding Options

TuxDroid Capture includes **four hand-crafted, 100% pure-vector SVG identity options**, jointly developed and visually reviewed across launcher sizes (`128px` down to `16px`), monochrome symbolic icons, and theme-adaptive `1200×240` README banners.

Every file uses native SVG geometry and outlined `<path>` typography—**zero embedded raster images, zero filters, zero scripts, and zero external font dependencies**.

---

## Side-by-side comparison sheet

<p align="center">
  <a href="branding/comparison.svg">
    <img src="branding/comparison.svg" alt="Side-by-side pure-vector comparison of four TuxDroid Capture branding options: Tux Lens, Tux Droid, Patchbay, and Studio Cut" width="100%">
  </a>
  <br>
  <sub><a href="branding/comparison.svg">Open full-size vector comparison sheet (1920 × 1384 SVG)</a></sub>
</p>

---

## The four options

| Option | Identity | Concept | Personality | Asset folder |
|---|---|---|---|---|
| **A** | **Tux Lens** | Geometric penguin profile inside a smartphone frame whose camera-lens eye projects a cobalt capture beam above an amber beak. Directly bridges sibling *WinDroid Capture* DNA. | Expressive, unmistakable | [`docs/branding/a-tux-lens/`](branding/a-tux-lens/) |
| **B** | **Tux Droid** | Android emerald dome &amp; antennae fused with a minimalist penguin tuxedo and a mathematically symmetric 6-blade cobalt camera aperture. | Friendly, iconic mascot | [`docs/branding/b-tux-droid/`](branding/b-tux-droid/) |
| **C** *(previewed in README)* | **Patchbay** | One sky/cobalt signal bus splits through symmetric curves toward an air-gapped video rectangle and audio circle—*one phone, two PipeWire outputs*. | Contemporary, hardware-grade | [`docs/branding/c-patchbay/`](branding/c-patchbay/) |
| **D** | **Studio Cut** | Swiss modernist straight-spine **D** with a crisp negative-space **T** cutout and a detached cobalt recording tally bar above the flat shoulder. | Editorial, studio-minimal | [`docs/branding/d-studio-cut/`](branding/d-studio-cut/) |

---

## Individual previews

### Option A — Tux Lens

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="branding/a-tux-lens/banner-dark.svg">
    <img src="branding/a-tux-lens/banner-light.svg" alt="Tux Lens banner" width="840">
  </picture>
</p>

| Dark (`128px`) | Light (`128px`) | Symbolic (`16px` shown at `48px`) |
|:---:|:---:|:---:|
| <img src="branding/a-tux-lens/icon-dark.svg" alt="Tux Lens dark icon" width="84"> | <img src="branding/a-tux-lens/icon-light.svg" alt="Tux Lens light icon" width="84"> | <img src="branding/a-tux-lens/icon-symbolic.svg" alt="Tux Lens symbolic icon" width="48"> |

---

### Option B — Tux Droid

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="branding/b-tux-droid/banner-dark.svg">
    <img src="branding/b-tux-droid/banner-light.svg" alt="Tux Droid banner" width="840">
  </picture>
</p>

| Dark (`128px`) | Light (`128px`) | Symbolic (`16px` shown at `48px`) |
|:---:|:---:|:---:|
| <img src="branding/b-tux-droid/icon-dark.svg" alt="Tux Droid dark icon" width="84"> | <img src="branding/b-tux-droid/icon-light.svg" alt="Tux Droid light icon" width="84"> | <img src="branding/b-tux-droid/icon-symbolic.svg" alt="Tux Droid symbolic icon" width="48"> |

---

### Option C — Patchbay *(Recommended / currently previewed in README)*

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="branding/c-patchbay/banner-dark.svg">
    <img src="branding/c-patchbay/banner-light.svg" alt="Patchbay banner" width="840">
  </picture>
</p>

| Dark (`128px`) | Light (`128px`) | Symbolic (`16px` shown at `48px`) |
|:---:|:---:|:---:|
| <img src="branding/c-patchbay/icon-dark.svg" alt="Patchbay dark icon" width="84"> | <img src="branding/c-patchbay/icon-light.svg" alt="Patchbay light icon" width="84"> | <img src="branding/c-patchbay/icon-symbolic.svg" alt="Patchbay symbolic icon" width="48"> |

---

### Option D — Studio Cut

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="branding/d-studio-cut/banner-dark.svg">
    <img src="branding/d-studio-cut/banner-light.svg" alt="Studio Cut banner" width="840">
  </picture>
</p>

| Dark (`128px`) | Light (`128px`) | Symbolic (`16px` shown at `48px`) |
|:---:|:---:|:---:|
| <img src="branding/d-studio-cut/icon-dark.svg" alt="Studio Cut dark icon" width="84"> | <img src="branding/d-studio-cut/icon-light.svg" alt="Studio Cut light icon" width="84"> | <img src="branding/d-studio-cut/icon-symbolic.svg" alt="Studio Cut symbolic icon" width="48"> |

---

## Asset inventory & switching the active README identity

Every option folder exposes the exact same five files:

| File | Purpose | ViewBox |
|---|---|---|
| `icon-dark.svg` | Dark desktop application icon | `0 0 128 128` |
| `icon-light.svg` | Light desktop application icon | `0 0 128 128` |
| `icon-symbolic.svg` | Monochrome UI / tray symbolic icon (`currentColor`) | `0 0 16 16` |
| `banner-dark.svg` | Dark GitHub README hero banner (outlined `<path>` text) | `0 0 1200 240` |
| `banner-light.svg` | Light GitHub README hero banner (outlined `<path>` text) | `0 0 1200 240` |

To preview a different option in [`README.md`](../README.md), replace `c-patchbay/` in the top `<picture>` hero block with `a-tux-lens/`, `b-tux-droid/`, or `d-studio-cut/`. Once you select a final winner, we can also install its `icon-dark.svg` and `icon-symbolic.svg` into `data/icons/` and wire `Icon=io.github.wellivea1.TuxDroidCapture` in [`io.github.wellivea1.TuxDroidCapture.desktop`](../data/io.github.wellivea1.TuxDroidCapture.desktop).

---

[Back to README](../README.md)
