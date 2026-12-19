# ALICE Brand Assets

Confirmed on 2026-10-13 as the official product logo: an open brown-and-gold spellbook with aligned ivory pages and three four-pointed gold stars.

## Official Files

### Core Product Mark
- [alice-logo.svg](alice-logo.svg): Vector master, transparent background, 1:1 aspect ratio.
- [alice-logo.png](alice-logo.png): 1024 × 1024 transparent PNG preview.

### Lockups & Monochrome Seal
- [alice-lockup-light.svg](alice-lockup-light.svg) / [alice-lockup-dark.svg](alice-lockup-dark.svg): Official horizontal spellbook + `ALICE` wordmark lockup (`400 × 104`, transparent background) for light warm-paper and dark charcoal surfaces.
- [alice-seal-mono.svg](alice-seal-mono.svg): Single-color (`currentColor`) circular bookplate seal (`256 × 256`) for monochrome badges, print, and watermarks.

### Banners & Social Preview Cards
- [alice-banner-light-zh.svg](alice-banner-light-zh.svg) / [alice-banner-light-zh.png](alice-banner-light-zh.png) (`1600 × 450`): Simplified Chinese warm-paper Pencil Sketch header banner for `README.md` light mode.
- [alice-banner-dark-zh.svg](alice-banner-dark-zh.svg) / [alice-banner-dark-zh.png](alice-banner-dark-zh.png) (`1600 × 450`): Simplified Chinese charcoal Sketch header banner for `README.md` dark mode.
- [alice-banner-light.svg](alice-banner-light.svg) / [alice-banner-light.png](alice-banner-light.png) (`1600 × 450`): English warm-paper Pencil Sketch header banner for `README.en.md` and light themes.
- [alice-banner-dark.svg](alice-banner-dark.svg) / [alice-banner-dark.png](alice-banner-dark.png) (`1600 × 450`): English charcoal Sketch header banner for `README.en.md` and dark themes.
- [alice-social-zh.png](alice-social-zh.png) / [alice-social-en.png](alice-social-en.png) (`1280 × 640`): Bilingual OpenGraph and GitHub Social Preview cards.

Web-ready copies of the lockups, banners, social cards, topological local architecture diagrams (`architecture-zh/en.svg` and `.png`), and distraction-free framed product shots (`showcase-semantic.png`, `showcase-sidebar.png`, `showcase-similar.png`, `showcase-tagging.png`) are mirrored in `site/assets/brand/` for GitHub Pages deployment.

Preserve the proportions, three-star layout, brown-and-gold palette, and master padding of [alice-logo.svg](alice-logo.svg). Do not stretch, crop, or recolor the core mark to match UI themes. The desktop UI renders the static SVG directly; OS and installer icons use PNG/ICO assets generated from the same master.

## Updating Icons

Run from the repository root:

```powershell
node scripts/update_brand_icons.mjs
```

The script invokes the desktop workspace's Tauri CLI to generate transparent PNGs and multi-size ICOs from the SVG master, updating web, Windows, and Linux desktop icons without extra image-processing dependencies.
