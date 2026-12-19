# UI System

> **Document Type**: Living Technical Reference

The desktop UI is built with React 19, TypeScript, and Vite in `apps/desktop/src/`, styled via modular CSS tokens, and paired with an independent Rust `wgpu` + `egui` native viewer window.

## Frontend Structure (`apps/desktop/src/`)

| Area | Key Modules |
| --- | --- |
| Shell & Navigation | `app.tsx`, `app-workspace.tsx`, `title-bar.tsx`, `sidebar.tsx`, `resize-handles.tsx`, `notification-stack.tsx` |
| Gallery & Views | `browser-page.tsx`, `virtual-gallery.tsx`, `collections-page.tsx`, `collection-grid.tsx`, `view-menu.tsx`, `thumbnail-store.ts` |
| Search & Filtering | `search-modes.tsx`, `search-result-banner.tsx`, `filter-model.ts`, `filter-summary.ts`, `color-query.tsx`, `date-filter.tsx`, `tag-search.tsx` |
| Inspection & Editing | `selection-inspector.tsx`, `tag-editor.tsx`, `duplicate-review.tsx`, `app-dialogs.tsx`, `app-dialogs-layer.tsx` |
| Settings & User | `settings-page.tsx`, `settings/` (`settings-nav.tsx`, `settings-primitives.tsx`, `appearance-panel.tsx`, `browsing-panel.tsx`, `directories-panel.tsx`, `ai-models-panel.tsx`, `data-migration-panel.tsx`, `system-about-panel.tsx`, `types.ts`), `settings-semantic-section.tsx`, `settings-watched-directories.tsx`, `model-sources.tsx`, `settings-help.tsx`, `user-page.tsx` |
| State Hooks | `hooks/use-browser-session.ts`, `hooks/use-image-filters.ts`, `hooks/use-unified-search.ts`, `hooks/use-thumbnails.ts`, `hooks/use-native-preview.ts`, `hooks/use-theme-state.ts`, `hooks/use-collections.ts`, `hooks/use-data-exchange.ts` |
| Backend Facade & Harnesses | `backend.ts`, `data-exchange.ts`, `app-harness.tsx`, `interaction-harness.tsx` |

### Navigation & Session State

- **Frameless Window**: Both Linux and Windows use a custom title bar with 8 px edge and 14 px corner resize hit targets calling Tauri `startResizeDragging`.
- **Fixed Navigation Rail**: Top items for Overview, Collections, and User; bottom item for Settings.
- **Tabbed Settings Center**: Settings uses a sticky left category rail (6 tabs: Appearance, Browsing & tags, Folders & watching, AI & models, Data & migration, System & about; collapsing to horizontal pills at ≤ 960 px) paired with an instant cross-tab search bar (`Esc` clears), collapsible low-frequency maintenance panels (such as root-folder path relinking), and a unified Hugging Face / ModelScope mirror selector inside the in-app model downloader.
- **Scoped Sessions**: `App` maintains independent browsing snapshots per scope (`overview` or `collection:<uuid>`), preserving filter draft, applied query, paginated items/cursor, active detail, selection, layout mode, and `scrollTop`. Switching scopes advances a query generation counter to discard stale async responses.

## Collection Creation & Data Exchange

- **Initial content**: Select images and folders together when creating a collection. Both pickers accept multiple paths and append new selections without duplicating a staged path. If the name is blank and exactly one folder is selected, the dialog suggests that folder's name. Selecting multiple folders clears the suggestion but leaves a manually entered name intact.
- **Tag conflicts**: In **Settings → Browsing & tags → Default tag import conflict action**, choose manual review (default), overwrite, or merge. Merge keeps tags not listed in the package; for matching names it applies the package's accepted or rejected state.
- **Progress and failures**: Data exchange uses the same task tray style as inference, with indeterminate progress while package operations are pending. The dismissible import failure card shows why an import failed and supports per-record review for partial failures. A data-only package requires a matching local original; if one is missing, import the original first or ask for a package that includes it.
- **Export filename**: The save dialog suggests `ALICE_<scope>_<with-originals|data-only>_YYYYMMDD-HHmmss.taggerpack` and allows editing the name before saving.

## Layout Views & Performance

- **Virtualized Gallery (`virtual-gallery.tsx`)**: The gallery viewport is the single vertical scroll container, supporting three absolute-positioned virtualized layouts:
  - **Masonry**: Responsive 1–5 columns calculated from viewport width, with 70%–130% target card zoom and `1:3..3:1` aspect clamping.
  - **Grid**: 6 / 10 / 16 column presets mapped to `quality` / `balanced` / `economy` thumbnail profiles, shrinking column count cleanly on narrower viewports.
  - **List**: Fixed-height rows spanning the content width.
- **Fullscreen & Sidebar**: Pressing `F11` toggles in-app fullscreen browsing. The detail inspector is an external collapsible sibling column (340/300 px fixed inner width clipped by its outer track) so opening/closing animations keep tag wrapping stable.
- **Unified Search & Draft/Applied State**: The top search bar (`Ctrl+K`) switches between Filename, Tag, and Semantic modes. Editing filters updates the draft state; applying filters resets the result list, cursor, and selection atomically. Semantic search and fingerprint similarity results render directly inside the main gallery with an inline context banner. Semantic search shows up to 80 ranked results initially; use **Show more** in the banner to increase the limit by 80 at a time, up to 500. The displayed count is not a total match count.
- **Per-Image Thumbnail Subscriptions**: `ThumbnailStore` (`thumbnail-store.ts`) tracks bounded LRU URLs per image ID and notifies individual cards on readiness, protecting visible items and collection covers.
- **Portals & Accessibility**: `Dialog`, `ChoiceMenu`, `ToolbarMenu`, `DateFilter`, and context menus render via `document.body` portals with layered z-index ordering, full keyboard navigation (`Tab`, arrows, `Home`/`End`, `Escape`), and focus restoration.

## Theme & Styling Tokens

`apps/desktop/src/style.css` imports modular stylesheets in strict cascade order from `apps/desktop/src/styles/`: `foundation.css`, `components.css`, `motion.css`, `workspace.css`, `palettes.css`, `commands.css`, `gallery.css`, `query.css`, `semantic-search.css`, `settings.css`, and `choice-groups.css`.

- **Six Theme Palettes (`light` and `dark` modes)**: `gold` (default), `red`, `pink`, `blue`, `white`, and `green`. Each palette defines a full semantic role set (`--ui-accent`, `--ui-accent-strong`, `--ui-accent-secondary`, `--ui-accent-highlight`, `--ui-accent-ink`, `--ui-on-accent`, `--ui-control-active`, `--ui-control-active-hover`, `--ui-selection-fill`, `--ui-selection-fill-strong`, `--ui-focus-border`), leaving canvas/surface/danger/warning tokens governed by light/dark mode.
- **Logo & Contrast**: The ALICE spellbook logo (`assets/branding/alice-logo.svg`) keeps its original gold-brown colors across all themes. Automated interaction tests enforce at least 4.5:1 text contrast and 3:1 focus-outline contrast across all 12 palette/mode combinations.
- **Motion**: Shared motion tokens govern transitions, button ripples, and programmatic keyboard/scroll-to-top animations, honoring both the in-app reduced-motion preference and OS `prefers-reduced-motion`.

## Native Viewer Window Behavior

Implemented in `apps/desktop/src-tauri/src/native_viewer/`, the native viewer runs as an independent `wgpu` + `egui` process per open action:

- **Initial Sizing**: Sizes the window to fit the image's physical pixels inside 92% of the canvas area (without upscaling small images) plus 340 logical px for the detail sidebar and 76 logical px for top controls, clamped to 90% of the active monitor work area (minimum 640×420 logical px).
- **Rendering & Controls**: Uploads large images as up to 4096 px GPU tiles with linear-light mipmaps and trilinear downsampling. Zooming, panning, and non-destructive 90° rotation update GPU uniforms directly. Custom frameless chrome provides a filename title bar, page navigation, zoom/reset controls, rotation, context menu, and a collapsible detail sidebar with text/tag selection and `Ctrl+C` copy.
- **Theme Sync**: Follows the main window's resolved `light` or `dark` mode in real time via `native_preview_theme`, maintaining ≥ 4.5:1 contrast across all `egui` widget states.

## Localization (`zh-CN` / `en`)

- **UI Languages**: Supports Simplified Chinese (`zh-CN`) and English (`en`), with English translation maps organized by surface (`ui-text.ts`, `browser-english.ts`, `detail-english.ts`, `dialog-english.ts`, `model-english.ts`, `notification-english.ts`, `results-english.ts`, `settings-english.ts`).
- **Tag Display Modes**: Independent of UI language, tags can render as Chinese-first, bilingual (Chinese + English), or English-only using the bundled dictionary (`apps/desktop/public/tag-translations-zh.json`) and optional custom overrides.
