# ALICE Brand Assets

Confirmed on 2026-10-13 as the official product logo: an open brown-and-gold spellbook with aligned ivory pages and three four-pointed gold stars.

## Official Files

- [alice-logo.svg](alice-logo.svg): Vector master, transparent background, 1:1 aspect ratio.
- [alice-logo.png](alice-logo.png): 1024 × 1024 transparent PNG preview.

Preserve the proportions, three-star layout, brown-and-gold palette, and master padding. Do not stretch, crop, or recolor the mark to match UI themes. The desktop UI renders the static SVG directly; OS and installer icons use PNG/ICO assets generated from the same master.

## Updating Icons

Run from the repository root:

```powershell
node scripts/update_brand_icons.mjs
```

The script invokes the desktop workspace's Tauri CLI to generate transparent PNGs and multi-size ICOs from the SVG master, updating web, Windows, and Linux desktop icons without extra image-processing dependencies.
