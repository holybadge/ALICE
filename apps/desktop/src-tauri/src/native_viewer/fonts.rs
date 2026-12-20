use ab_glyph::{Font as _, FontRef, GlyphId};
use std::{
    borrow::Cow,
    cmp::Reverse,
    collections::{HashMap, HashSet},
    fs,
    path::{Path, PathBuf},
    sync::{mpsc, Arc, Mutex, OnceLock},
    thread,
    time::{Duration, Instant},
};

#[cfg(all(unix, not(target_os = "macos")))]
use std::{
    ffi::OsStr,
    io::{Read, Seek, SeekFrom},
    os::unix::ffi::OsStrExt,
    process::{Command, Stdio},
};

const MAX_FONT_FILE_BYTES: u64 = 64 * 1024 * 1024;
const MAX_FC_MATCH_CANDIDATES: usize = 64;
#[cfg(all(unix, not(target_os = "macos")))]
const MAX_FC_MATCH_OUTPUT_BYTES: usize = 256 * 1024;
const MAX_SCAN_DEPTH: usize = 4;
const MAX_SCAN_ENTRIES: usize = 4096;
const MAX_CANDIDATE_FILE_READS: usize = 24;
const STATIC_FALLBACK_RESERVED_READS: usize = 8;
const MAX_COLLECTION_FACES_TO_PROBE: u32 = 16;
const MAX_EVICTED_RESERVE: usize = 4;
const MAX_LOADED_FALLBACK_FONTS: usize = 3;
/// Maximum number of glyphs whose parser-computed outlines are checked at
/// startup per face. Small and medium fonts are checked exhaustively; larger
/// faces are sampled deterministically at startup and additionally guarded
/// before atlas allocation at actual render scale via `sanitize_text_for_render`.
const MAX_OUTLINE_VALIDATION_GLYPHS: usize = 1024;
const OUTLINE_DEADLINE_CHECK_STRIDE: usize = 32;
const MAX_RENDER_GLYPH_CACHE_ENTRIES: usize = 8192;
/// Matches `epaint-0.31.1/src/text/fonts.rs` (`max_texture_side.at_most(16 * 1024)`).
const EPAINT_MAX_ATLAS_WIDTH: usize = 16 * 1024;
/// Worst-case UI preload font size (Heading=18pt, with headroom) and HiDPI scale
/// used at startup to reject any system font whose implicit egui/epaint glyphs
/// (preloaded ASCII, `°`, `•`, `◻`, `…`, `U+FFFD`) could overflow a 1024px atlas.
const IMPLICIT_GLYPH_CHECK_PT: f32 = 20.0;
const IMPLICIT_GLYPH_CHECK_PPP: f32 = 4.0;
const IMPLICIT_GLYPH_MIN_ATLAS_SIDE: usize = 1024;

const DISCOVERY_STARTUP_BUDGET: Duration = Duration::from_millis(1200);
const STATIC_FALLBACK_TIME_RESERVE: Duration = Duration::from_millis(350);
#[cfg(all(unix, not(target_os = "macos")))]
const FC_MATCH_PRIMARY_TIMEOUT: Duration = Duration::from_millis(350);
#[cfg(all(unix, not(target_os = "macos")))]
const FC_MATCH_SECONDARY_TIMEOUT: Duration = Duration::from_millis(200);
#[cfg(all(unix, not(target_os = "macos")))]
const COMMAND_WAIT_POLL_INTERVAL: Duration = Duration::from_millis(10);

const PROBE_PX_SCALE: f32 = 16.0;
const MAX_PROBE_OUTLINE_DIM_PX: f32 = 128.0;
/// Maximum allowed glyph or font-wide bounding box extent in units of `em`.
/// Real CJK/math fonts sit well below this (e.g. Noto Sans CJK ~3.9em wide),
/// while rejecting pathological faces whose glyphs could exceed epaint's
/// texture atlas width at viewer UI sizes.
const MAX_FONT_BBOX_IN_EM: f32 = 12.0;

const SIMPLIFIED_HAN_PROBES: [char; 4] = ['中', '文', '图', '标'];
const TRADITIONAL_HAN_PROBES: [char; 4] = ['中', '文', '圖', '標'];
const GENERAL_HAN_PROBES: [char; 3] = ['中', '文', '一'];
const KANA_PROBES: [char; 2] = ['あ', 'ア'];
const HANGUL_PROBES: [char; 2] = ['한', '가'];
const ASCII_PROBES: [char; 3] = ['A', 'a', '0'];

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
enum PreferredCjkLocale {
    ZhCn,
    ZhTw,
    ZhHk,
    Ja,
    Ko,
}

impl PreferredCjkLocale {
    #[cfg_attr(not(all(unix, not(target_os = "macos"))), allow(dead_code))]
    fn from_locale(locale: Option<&str>) -> Self {
        let Some(raw) = locale else {
            return Self::ZhCn;
        };
        let normalized = raw
            .split(['.', '@'])
            .next()
            .unwrap_or("")
            .trim()
            .to_ascii_lowercase()
            .replace('_', "-");
        if normalized.starts_with("zh-tw") || normalized.starts_with("zh-hant") {
            Self::ZhTw
        } else if normalized.starts_with("zh-hk") || normalized.starts_with("zh-mo") {
            Self::ZhHk
        } else if normalized.starts_with("ja") {
            Self::Ja
        } else if normalized.starts_with("ko") {
            Self::Ko
        } else {
            Self::ZhCn
        }
    }

    #[cfg_attr(not(all(unix, not(target_os = "macos"))), allow(dead_code))]
    fn fontconfig_pattern(self) -> &'static str {
        match self {
            Self::ZhCn => "sans-serif:lang=zh-cn",
            Self::ZhTw => "sans-serif:lang=zh-tw",
            Self::ZhHk => "sans-serif:lang=zh-hk",
            Self::Ja => "sans-serif:lang=ja",
            Self::Ko => "sans-serif:lang=ko",
        }
    }

    fn prefers_traditional_han(self) -> bool {
        matches!(self, Self::ZhTw | Self::ZhHk)
    }

    fn prefers_simplified_han_first(self) -> bool {
        matches!(self, Self::ZhCn)
    }
}

#[derive(Clone, Debug, Eq, Hash, PartialEq)]
pub(super) struct FontCandidate {
    pub(super) path: PathBuf,
    /// `Some(idx)` probes that specific face index; `None` inspects all faces
    /// in a `.ttc`/`.otc` collection (bounded by `MAX_COLLECTION_FACES_TO_PROBE`)
    /// from a single file read.
    pub(super) face_index: Option<u32>,
}

impl FontCandidate {
    fn with_index(path: impl Into<PathBuf>, face_index: u32) -> Self {
        Self {
            path: path.into(),
            face_index: Some(face_index),
        }
    }

    fn any_face(path: impl Into<PathBuf>) -> Self {
        Self {
            path: path.into(),
            face_index: None,
        }
    }
}

#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
struct ScriptCoverage {
    simplified_han: bool,
    traditional_han: bool,
    general_han: bool,
    kana: bool,
    hangul: bool,
    ascii: bool,
}

impl ScriptCoverage {
    fn union(self, other: Self) -> Self {
        Self {
            simplified_han: self.simplified_han || other.simplified_han,
            traditional_han: self.traditional_han || other.traditional_han,
            general_han: self.general_han || other.general_han,
            kana: self.kana || other.kana,
            hangul: self.hangul || other.hangul,
            ascii: self.ascii || other.ascii,
        }
    }

    fn cjk_only(self) -> Self {
        Self {
            ascii: false,
            ..self
        }
    }

    fn adds_cjk_coverage(self, covered: Self) -> bool {
        let covered = covered.cjk_only();
        self.cjk_only().union(covered) != covered
    }

    fn has_any_cjk(self) -> bool {
        self.simplified_han || self.traditional_han || self.general_han || self.kana || self.hangul
    }

    fn covers_all_cjk_scripts(self, locale: PreferredCjkLocale) -> bool {
        let han_ready = if locale.prefers_traditional_han() {
            self.traditional_han && self.simplified_han
        } else {
            self.simplified_han
        };
        han_ready && self.kana && self.hangul
    }

    fn distinct_cjk_script_weight(self, locale: PreferredCjkLocale) -> u32 {
        let mut weight = 0u32;
        if self.traditional_han {
            weight += if locale.prefers_traditional_han() {
                8
            } else {
                2
            };
        }
        if self.simplified_han {
            weight += if locale.prefers_simplified_han_first() {
                8
            } else {
                6
            };
        }
        if self.general_han {
            weight += 2;
        }
        if self.kana {
            weight += if locale == PreferredCjkLocale::Ja {
                8
            } else {
                4
            };
        }
        if self.hangul {
            weight += if locale == PreferredCjkLocale::Ko {
                8
            } else {
                4
            };
        }
        weight
    }

    fn score_for_locale(self, locale: PreferredCjkLocale) -> u32 {
        let mut score = 0u32;
        match locale {
            PreferredCjkLocale::ZhCn => {
                if self.simplified_han {
                    score += 8;
                }
                if self.traditional_han {
                    score += 2;
                }
            }
            PreferredCjkLocale::ZhTw | PreferredCjkLocale::ZhHk => {
                if self.traditional_han {
                    score += 8;
                }
                if self.simplified_han {
                    score += 3;
                }
            }
            PreferredCjkLocale::Ja => {
                if self.kana {
                    score += 8;
                }
                if self.general_han {
                    score += 4;
                }
                if self.simplified_han {
                    score += 2;
                }
            }
            PreferredCjkLocale::Ko => {
                if self.hangul {
                    score += 8;
                }
                if self.general_han {
                    score += 3;
                }
                if self.simplified_han {
                    score += 2;
                }
            }
        }
        if self.general_han {
            score += 2;
        }
        if self.kana {
            score += 1;
        }
        if self.hangul {
            score += 1;
        }
        if self.ascii {
            score += 1;
        }
        score
    }
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
enum GlyphProbe {
    Missing,
    Valid,
    InvalidBounds,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
enum OutlineValidation {
    Valid,
    Invalid,
    TimedOut,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
enum CoverageCheck {
    Valid(ScriptCoverage),
    Invalid,
    TimedOut,
}

enum FaceSelection {
    Selected(LoadedSystemFont, ScriptCoverage),
    Rejected,
    TimedOut,
}

#[derive(Clone, Debug)]
pub(super) struct LoadedSystemFont {
    pub(super) bytes: Arc<[u8]>,
    pub(super) face_index: u32,
    pub(super) has_ascii: bool,
}

#[derive(Clone, Debug)]
struct RetainedFont {
    font: LoadedSystemFont,
    coverage: ScriptCoverage,
}

fn cached_system_fonts() -> &'static [LoadedSystemFont] {
    static CACHED_SYSTEM_FONTS: OnceLock<Vec<LoadedSystemFont>> = OnceLock::new();
    CACHED_SYSTEM_FONTS.get_or_init(discover_and_load_system_fonts)
}

const FRAME_FONT_GUARD_STATE_ID: &str = "alice_native_viewer_frame_font_guard_state";

#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
struct FrameFontGuardState {
    last_key: Option<(u32, usize, u32)>,
    installed_mask: u8,
}

fn all_fonts_mask(len: usize) -> u8 {
    let clamped = len.min(8);
    if clamped == 8 {
        u8::MAX
    } else {
        (1u8 << clamped) - 1
    }
}

fn frame_font_guard_id() -> egui::Id {
    egui::Id::new(FRAME_FONT_GUARD_STATE_ID)
}

fn active_font_mask_for_context(ctx: &egui::Context, len: usize) -> u8 {
    ctx.data(|d| d.get_temp::<FrameFontGuardState>(frame_font_guard_id()))
        .map(|s| s.installed_mask)
        .unwrap_or_else(|| all_fonts_mask(len))
}

fn apply_system_fonts_with_mask(
    fonts: &mut egui::FontDefinitions,
    loaded: &[LoadedSystemFont],
    active_mask: u8,
    mut make_data: impl FnMut(usize, &LoadedSystemFont) -> egui::FontData,
) {
    let mut names = Vec::with_capacity(loaded.len());
    let mut primary_has_ascii = false;
    for (idx, font) in loaded.iter().enumerate() {
        if idx >= 8 || (active_mask & (1u8 << idx)) == 0 {
            continue;
        }
        let name = if names.is_empty() {
            primary_has_ascii = font.has_ascii;
            "tagger-cjk".to_string()
        } else {
            format!("tagger-cjk-fallback-{}", names.len())
        };
        let mut data = make_data(idx, font);
        data.index = font.face_index;
        fonts.font_data.insert(name.clone(), data.into());
        names.push(name);
    }

    insert_loaded_font_names(fonts, &names, primary_has_ascii);
}

pub(super) fn configure_context_fonts(context: &egui::Context) {
    let loaded = cached_system_fonts();
    let mask = all_fonts_mask(loaded.len());
    let mut fonts = egui::FontDefinitions::default();
    apply_system_fonts_with_mask(&mut fonts, loaded, mask, |idx, _| {
        egui::FontData::from_static(&loaded[idx].bytes)
    });
    context.set_fonts(fonts);
    context.data_mut(|d| {
        d.insert_temp(
            frame_font_guard_id(),
            FrameFontGuardState {
                last_key: None,
                installed_mask: mask,
            },
        );
    });
}

fn safe_font_mask_for_frame(
    loaded: &[LoadedSystemFont],
    max_ui_pt: f32,
    pixels_per_point: f32,
    max_atlas_side: usize,
) -> u8 {
    let mut mask = 0u8;
    for (idx, font) in loaded.iter().enumerate().take(8) {
        let Ok(font_ref) = FontRef::try_from_slice_and_index(&font.bytes, font.face_index) else {
            continue;
        };
        if validate_implicit_egui_glyphs_at_scale(
            &font_ref,
            max_ui_pt,
            pixels_per_point,
            max_atlas_side,
            None,
        ) == OutlineValidation::Valid
        {
            mask |= 1u8 << idx;
        }
    }
    mask
}

fn max_implicit_font_size_pt(context: &egui::Context) -> f32 {
    let style_max = context
        .style()
        .text_styles
        .values()
        .map(|id| id.size)
        .fold(0.0_f32, f32::max);
    style_max.max(18.0)
}

fn ensure_fonts_safe_for_frame_inner(
    context: &egui::Context,
    raw_input: &egui::RawInput,
    loaded: &[LoadedSystemFont],
    mut make_data: impl FnMut(usize, &LoadedSystemFont) -> egui::FontData,
) -> u8 {
    if loaded.is_empty() {
        return 0;
    }
    let native_ppp = raw_input
        .viewport()
        .native_pixels_per_point
        .or_else(|| context.native_pixels_per_point())
        .unwrap_or(1.0);
    let raw_ppp = context.zoom_factor() * native_ppp;
    let live_ppp = if raw_ppp.is_finite() && raw_ppp > 0.0 {
        raw_ppp
    } else {
        1.0
    };
    let live_atlas = raw_input
        .max_texture_side
        .unwrap_or_else(|| context.input(|i| i.max_texture_side))
        .min(EPAINT_MAX_ATLAS_WIDTH);
    let max_pt = max_implicit_font_size_pt(context);
    let key = (live_ppp.to_bits(), live_atlas, max_pt.to_bits());

    let prev = context
        .data(|d| d.get_temp::<FrameFontGuardState>(frame_font_guard_id()))
        .unwrap_or(FrameFontGuardState {
            last_key: None,
            installed_mask: all_fonts_mask(loaded.len()),
        });
    if prev.last_key == Some(key) {
        return prev.installed_mask;
    }

    let safe_mask = safe_font_mask_for_frame(loaded, max_pt, live_ppp, live_atlas);
    if safe_mask != prev.installed_mask {
        let mut fonts = egui::FontDefinitions::default();
        apply_system_fonts_with_mask(&mut fonts, loaded, safe_mask, |idx, font| {
            make_data(idx, font)
        });
        context.set_fonts(fonts);
    }
    context.data_mut(|d| {
        d.insert_temp(
            frame_font_guard_id(),
            FrameFontGuardState {
                last_key: Some(key),
                installed_mask: safe_mask,
            },
        );
    });
    safe_mask
}

/// Validates every installed system font's implicit `egui`/`epaint` glyphs against
/// the upcoming frame's live `pixels_per_point` and `max_texture_side` BEFORE
/// `egui::Context::run` enters `begin_pass`, dropping any face that would overflow
/// the atlas at the active scale and restoring it when the scale returns to range.
pub(super) fn ensure_fonts_safe_for_frame(context: &egui::Context, raw_input: &egui::RawInput) {
    let loaded = cached_system_fonts();
    let _ = ensure_fonts_safe_for_frame_inner(context, raw_input, loaded, |idx, _| {
        egui::FontData::from_static(&loaded[idx].bytes)
    });
}

#[cfg(test)]
pub(super) fn install_system_fonts(fonts: &mut egui::FontDefinitions) {
    let loaded = cached_system_fonts();
    let mask = all_fonts_mask(loaded.len());
    apply_system_fonts_with_mask(fonts, loaded, mask, |idx, _| {
        egui::FontData::from_static(&loaded[idx].bytes)
    });
}

fn insert_loaded_font_names(
    fonts: &mut egui::FontDefinitions,
    names: &[String],
    primary_has_ascii: bool,
) {
    if names.is_empty() {
        return;
    }

    let proportional = fonts
        .families
        .entry(egui::FontFamily::Proportional)
        .or_default();
    let prop_pos = if primary_has_ascii {
        0
    } else {
        proportional.len().min(1)
    };
    for (offset, name) in names.iter().enumerate() {
        proportional.insert(prop_pos + offset, name.clone());
    }

    let monospace = fonts
        .families
        .entry(egui::FontFamily::Monospace)
        .or_default();
    // Preserve the built-in monospace Latin font ("Hack") at index 0 so fixed-width
    // technical values stay aligned while CJK filenames/tags still render cleanly.
    let mono_pos = monospace.len().min(1);
    for (offset, name) in names.iter().enumerate() {
        monospace.insert(mono_pos + offset, name.clone());
    }
}

/// Maximum single-glyph height guaranteed never to index out of bounds in
/// `epaint-0.31.1`'s `TextureAtlas::allocate` overflow path (`cursor.1 = image.height() / 3`
/// without resizing).
///
/// Proof: `max_height >= atlas_limit >= 1024` and before any allocation
/// `cursor.1 <= image.height()`. If `h <= atlas_limit / 3` (for every glyph in
/// the atlas), entering the overflow branch (`cursor.1 + max(row_height, h) > max_height`)
/// implies `image.height() >= cursor.1 > max_height - atlas_limit / 3 >= (2/3) * max_height`,
/// so `atlas_limit / 3 < image.height() / 2` and the overflow destination
/// `(image.height() / 3) + h < (5/6) * image.height() < image.height()`.
#[inline]
const fn safe_max_glyph_height(atlas_limit: usize) -> usize {
    atlas_limit / 3
}

/// Computes the exact pixel scale `epaint-0.31.1` passes to `ab_glyph` for a
/// face (`FontImplCache::font_impl` + `FontImpl::new` with default `tweak.scale == 1.0`).
fn epaint_scale_in_pixels(
    font_ref: &FontRef<'_>,
    font_size_pt: f32,
    pixels_per_point: f32,
) -> Option<u32> {
    let units_per_em = font_ref.units_per_em()?;
    if !units_per_em.is_finite() || units_per_em <= 0.0 {
        return None;
    }
    let font_scaling = font_ref.height_unscaled() / units_per_em;
    if !font_scaling.is_finite() || font_scaling <= 0.0 {
        return None;
    }
    let scale_in_pixels = pixels_per_point * font_size_pt * font_scaling;
    if !scale_in_pixels.is_finite() || scale_in_pixels < 0.0 {
        return None;
    }
    Some(scale_in_pixels.round() as u32)
}

fn glyph_fits_atlas_at_render_scale(
    font_ref: &FontRef<'_>,
    id: GlyphId,
    font_size_pt: f32,
    pixels_per_point: f32,
    atlas_limit: usize,
) -> bool {
    let Some(scale_in_pixels) = epaint_scale_in_pixels(font_ref, font_size_pt, pixels_per_point)
    else {
        return false;
    };
    if scale_in_pixels == 0 {
        return true;
    }
    let Some(outline) = font_ref.outline_glyph(id.with_scale(scale_in_pixels as f32)) else {
        return true;
    };
    let bb = outline.px_bounds();
    let w = bb.width();
    let h = bb.height();
    if !w.is_finite() || !h.is_finite() || w < 0.0 || h < 0.0 {
        return false;
    }
    let w_px = w as usize;
    let h_px = h as usize;
    w_px <= atlas_limit && h_px <= safe_max_glyph_height(atlas_limit)
}

/// Exact match of `epaint-0.31.1/src/text/font.rs::invisible_char`.
/// These characters always skip glyph lookup and atlas allocation. Line feeds
/// skip lookup only in layouts configured to break on newlines.
fn epaint_invisible_char(c: char) -> bool {
    matches!(
        c,
        '\r' | '\u{200B}'
            | '\u{200C}'
            | '\u{200D}'
            | '\u{200E}'
            | '\u{200F}'
            | '\u{202A}'
            | '\u{202B}'
            | '\u{202C}'
            | '\u{202D}'
            | '\u{202E}'
            | '\u{2060}'
            | '\u{2061}'
            | '\u{2062}'
            | '\u{2063}'
            | '\u{2064}'
            | '\u{2066}'
            | '\u{2067}'
            | '\u{2068}'
            | '\u{2069}'
            | '\u{206A}'
            | '\u{206B}'
            | '\u{206C}'
            | '\u{206D}'
            | '\u{206E}'
            | '\u{206F}'
            | '\u{FEFF}'
    )
}

fn is_direct_char_safe_in_loaded_fonts(
    loaded: &[LoadedSystemFont],
    active_mask: u8,
    ch: char,
    font_size_pt: f32,
    pixels_per_point: f32,
    atlas_limit: usize,
) -> bool {
    for (idx, font) in loaded.iter().enumerate() {
        if idx >= 8 || (active_mask & (1u8 << idx)) == 0 {
            continue;
        }
        let Ok(font_ref) = FontRef::try_from_slice_and_index(&font.bytes, font.face_index) else {
            continue;
        };
        let id = font_ref.glyph_id(ch);
        if id == GlyphId(0) {
            continue;
        }
        // epaint renders `ch` with the first font in the family that maps it.
        return glyph_fits_atlas_at_render_scale(
            &font_ref,
            id,
            font_size_pt,
            pixels_per_point,
            atlas_limit,
        );
    }
    true
}

/// Checks whether rendering `ch` at `(font_size_pt, pixels_per_point)` through
/// the active `loaded` system fonts fits inside epaint's texture atlas width and
/// overflow-safe height without panicking.
fn is_char_safe_in_loaded_fonts(
    loaded: &[LoadedSystemFont],
    active_mask: u8,
    ch: char,
    font_size_pt: f32,
    pixels_per_point: f32,
    max_atlas_side: usize,
) -> bool {
    if ch == '\n' || epaint_invisible_char(ch) {
        return true;
    }
    let atlas_limit = max_atlas_side.min(EPAINT_MAX_ATLAS_WIDTH);
    // epaint remaps '\t' and '\u{2009}' (THIN SPACE) to ' ' when ' ' is available,
    // and falls back to looking up the character itself otherwise.
    if matches!(ch, '\t' | '\u{2009}') {
        return is_direct_char_safe_in_loaded_fonts(
            loaded,
            active_mask,
            ' ',
            font_size_pt,
            pixels_per_point,
            atlas_limit,
        ) && is_direct_char_safe_in_loaded_fonts(
            loaded,
            active_mask,
            ch,
            font_size_pt,
            pixels_per_point,
            atlas_limit,
        );
    }
    is_direct_char_safe_in_loaded_fonts(
        loaded,
        active_mask,
        ch,
        font_size_pt,
        pixels_per_point,
        atlas_limit,
    )
}

fn safe_replacement_char(
    loaded: &[LoadedSystemFont],
    active_mask: u8,
    font_size_pt: f32,
    pixels_per_point: f32,
    max_atlas_side: usize,
) -> char {
    for candidate in ['\u{FFFD}', '?', ' '] {
        if is_char_safe_in_loaded_fonts(
            loaded,
            active_mask,
            candidate,
            font_size_pt,
            pixels_per_point,
            max_atlas_side,
        ) {
            return candidate;
        }
    }
    // Guaranteed invisible in epaint (zero atlas allocation).
    '\u{200B}'
}

type RenderGlyphCacheKey = (char, u32, u32, usize, u8);

fn sanitize_text_against_fonts<'a>(
    loaded: &[LoadedSystemFont],
    active_mask: u8,
    text: &'a str,
    font_size_pt: f32,
    pixels_per_point: f32,
    max_texture_side: usize,
    mut cache: Option<&mut HashMap<RenderGlyphCacheKey, bool>>,
) -> Cow<'a, str> {
    if loaded.is_empty() || active_mask == 0 || text.is_empty() {
        return Cow::Borrowed(text);
    }
    let effective_pt = if font_size_pt.is_finite() && font_size_pt > 0.0 {
        font_size_pt
    } else {
        14.0
    };
    let effective_ppp = if pixels_per_point.is_finite() && pixels_per_point > 0.0 {
        pixels_per_point
    } else {
        1.0
    };
    let pt_bits = effective_pt.to_bits();
    let ppp_bits = effective_ppp.to_bits();
    let max_atlas_side = max_texture_side.min(EPAINT_MAX_ATLAS_WIDTH);
    let mut sanitized: Option<String> = None;
    let mut replacement: Option<char> = None;

    for (byte_idx, ch) in text.char_indices() {
        let key = (ch, pt_bits, ppp_bits, max_atlas_side, active_mask);
        let safe = if let Some(cached) = cache.as_ref().and_then(|c| c.get(&key).copied()) {
            cached
        } else {
            let computed = is_char_safe_in_loaded_fonts(
                loaded,
                active_mask,
                ch,
                effective_pt,
                effective_ppp,
                max_atlas_side,
            );
            if let Some(c) = cache.as_deref_mut() {
                if c.len() >= MAX_RENDER_GLYPH_CACHE_ENTRIES {
                    c.clear();
                }
                c.insert(key, computed);
            }
            computed
        };
        if !safe {
            let buf = sanitized.get_or_insert_with(|| {
                let mut out = String::with_capacity(text.len());
                out.push_str(&text[..byte_idx]);
                out
            });
            let rep = *replacement.get_or_insert_with(|| {
                safe_replacement_char(
                    loaded,
                    active_mask,
                    effective_pt,
                    effective_ppp,
                    max_atlas_side,
                )
            });
            buf.push(rep);
        } else if let Some(buf) = sanitized.as_mut() {
            buf.push(ch);
        }
    }

    match sanitized {
        Some(owned) => Cow::Owned(owned),
        None => Cow::Borrowed(text),
    }
}

/// Guards text against render-time `epaint` texture atlas width and overflow-height
/// panics by substituting any character whose glyph in the active system fonts
/// would exceed the active atlas limits at epaint's exact per-face render scale.
fn sanitize_text_for_render_masked<'a>(
    text: &'a str,
    active_mask: u8,
    font_size_pt: f32,
    pixels_per_point: f32,
    max_texture_side: usize,
) -> Cow<'a, str> {
    static RENDER_GLYPH_CACHE: OnceLock<Mutex<HashMap<RenderGlyphCacheKey, bool>>> =
        OnceLock::new();
    let loaded = cached_system_fonts();
    if loaded.is_empty() || active_mask == 0 || text.is_empty() {
        return Cow::Borrowed(text);
    }
    let cache = RENDER_GLYPH_CACHE.get_or_init(|| Mutex::new(HashMap::new()));
    if let Ok(mut guard) = cache.lock() {
        sanitize_text_against_fonts(
            loaded,
            active_mask,
            text,
            font_size_pt,
            pixels_per_point,
            max_texture_side,
            Some(&mut guard),
        )
    } else {
        sanitize_text_against_fonts(
            loaded,
            active_mask,
            text,
            font_size_pt,
            pixels_per_point,
            max_texture_side,
            None,
        )
    }
}

pub(super) fn is_char_safe_in_ui(ui: &egui::Ui, ch: char, font_size_pt: f32) -> bool {
    let loaded = cached_system_fonts();
    if loaded.is_empty() {
        return true;
    }
    let ctx = ui.ctx();
    let active_mask = active_font_mask_for_context(ctx, loaded.len());
    if active_mask == 0 {
        return true;
    }
    let max_texture_side = ctx.input(|i| i.max_texture_side);
    is_char_safe_in_loaded_fonts(
        loaded,
        active_mask,
        ch,
        font_size_pt,
        ctx.pixels_per_point(),
        max_texture_side,
    )
}

pub(super) fn sanitize_ui_text<'a>(
    ui: &egui::Ui,
    text: &'a str,
    font_size_pt: f32,
) -> Cow<'a, str> {
    let ctx = ui.ctx();
    let active_mask = active_font_mask_for_context(ctx, cached_system_fonts().len());
    let max_texture_side = ctx.input(|i| i.max_texture_side);
    sanitize_text_for_render_masked(
        text,
        active_mask,
        font_size_pt,
        ctx.pixels_per_point(),
        max_texture_side,
    )
}

pub(super) fn sanitize_body_text<'a>(ui: &egui::Ui, text: &'a str) -> Cow<'a, str> {
    let body_size = ui
        .style()
        .text_styles
        .get(&egui::TextStyle::Body)
        .map(|id| id.size)
        .unwrap_or(14.0);
    let button_size = ui
        .style()
        .text_styles
        .get(&egui::TextStyle::Button)
        .map(|id| id.size)
        .unwrap_or(14.0);
    sanitize_ui_text(ui, text, body_size.max(button_size))
}

fn read_be_u16(bytes: &[u8], offset: usize) -> Option<u16> {
    let slice = bytes.get(offset..offset + 2)?;
    Some(u16::from_be_bytes([slice[0], slice[1]]))
}

fn read_be_i16(bytes: &[u8], offset: usize) -> Option<i16> {
    let slice = bytes.get(offset..offset + 2)?;
    Some(i16::from_be_bytes([slice[0], slice[1]]))
}

fn read_be_u32(bytes: &[u8], offset: usize) -> Option<u32> {
    let slice = bytes.get(offset..offset + 4)?;
    Some(u32::from_be_bytes([slice[0], slice[1], slice[2], slice[3]]))
}

/// Fast O(1) sanity check on the SFNT `head` global bounding box.
fn has_bounded_sfnt_head_bbox(bytes: &[u8], face_index: u32, units_per_em: f32) -> bool {
    let sfnt_offset = if bytes.len() >= 12 && &bytes[0..4] == b"ttcf" {
        let Some(num_fonts) = read_be_u32(bytes, 8) else {
            return false;
        };
        if face_index >= num_fonts {
            return false;
        }
        let Some(off) = read_be_u32(bytes, 12 + (face_index as usize) * 4) else {
            return false;
        };
        off as usize
    } else if face_index == 0 {
        0
    } else {
        return false;
    };

    let Some(num_tables) = read_be_u16(bytes, sfnt_offset + 4) else {
        return false;
    };
    let mut head_range: Option<(usize, usize)> = None;
    for i in 0..num_tables as usize {
        let rec = sfnt_offset + 12 + i * 16;
        let Some(tag) = bytes.get(rec..rec + 4) else {
            return false;
        };
        if tag != b"head" {
            continue;
        }
        let (Some(toff), Some(tlen)) = (read_be_u32(bytes, rec + 8), read_be_u32(bytes, rec + 12))
        else {
            return false;
        };
        let start = toff as usize;
        let Some(end) = start.checked_add(tlen as usize) else {
            return false;
        };
        if end > bytes.len() {
            return false;
        }
        head_range = Some((start, end));
        break;
    }

    let Some((head_start, head_end)) = head_range else {
        return false;
    };
    if head_end - head_start < 54 {
        return false;
    }
    let head = &bytes[head_start..head_end];
    let (Some(xmin), Some(ymin), Some(xmax), Some(ymax)) = (
        read_be_i16(head, 36),
        read_be_i16(head, 38),
        read_be_i16(head, 40),
        read_be_i16(head, 42),
    ) else {
        return false;
    };
    let max_units = MAX_FONT_BBOX_IN_EM * units_per_em;
    let head_w = (xmax as f32) - (xmin as f32);
    let head_h = (ymax as f32) - (ymin as f32);
    head_w >= 0.0 && head_h >= 0.0 && head_w <= max_units && head_h <= max_units
}

/// Validates parser-computed outline bounds (the exact `ab_glyph` / `ttf-parser`
/// outline path used for rendering, covering both TrueType and CFF/CFF2 without
/// trusting `head` or `glyf` header boxes) within a bounded glyph/time budget.
fn validate_parser_computed_outlines(
    font: &FontRef<'_>,
    units_per_em: f32,
    deadline: Instant,
) -> OutlineValidation {
    let glyph_count = font.glyph_count().min(u16::MAX as usize);
    if glyph_count == 0 {
        return OutlineValidation::Invalid;
    }
    let max_units = MAX_FONT_BBOX_IN_EM * units_per_em;
    let check_glyph = |gid: u16| -> bool {
        let Some(outline) = font.outline(GlyphId(gid)) else {
            return true;
        };
        let w = (outline.bounds.max.x - outline.bounds.min.x).abs();
        let h = (outline.bounds.max.y - outline.bounds.min.y).abs();
        w.is_finite() && h.is_finite() && w <= max_units && h <= max_units
    };

    if glyph_count <= MAX_OUTLINE_VALIDATION_GLYPHS {
        for gid in 0..glyph_count {
            if gid % OUTLINE_DEADLINE_CHECK_STRIDE == 0 && Instant::now() >= deadline {
                return OutlineValidation::TimedOut;
            }
            if !check_glyph(gid as u16) {
                return OutlineValidation::Invalid;
            }
        }
        return OutlineValidation::Valid;
    }

    // Large CJK faces (up to 65k glyphs): validate bounded deterministic stride
    // across the full glyph table at startup; implicit egui/epaint glyphs are
    // checked exhaustively below, and render-time sanitization enforces exact
    // atlas safety for every rendered glyph regardless of table size.
    for sample in 0..MAX_OUTLINE_VALIDATION_GLYPHS {
        if sample % OUTLINE_DEADLINE_CHECK_STRIDE == 0 && Instant::now() >= deadline {
            return OutlineValidation::TimedOut;
        }
        let gid = (sample * glyph_count) / MAX_OUTLINE_VALIDATION_GLYPHS;
        if !check_glyph(gid as u16) {
            return OutlineValidation::Invalid;
        }
    }
    OutlineValidation::Valid
}

/// Exhaustively validates every implicit glyph that `egui-0.31.1` / `epaint-0.31.1`
/// can rasterize automatically without passing through viewer text sanitization:
/// - `Font::preload_common_characters`: printable ASCII `32..=126`, `'°'`, `'•'`
/// - `Font::new` fallback glyph resolution: `'◻'`, `'?'`
/// - `TextWrapping` default elision character: `'…'`
/// - Unicode replacement character: `'\u{FFFD}'`
fn validate_implicit_egui_glyphs_at_scale(
    font: &FontRef<'_>,
    font_size_pt: f32,
    pixels_per_point: f32,
    atlas_limit: usize,
    deadline: Option<Instant>,
) -> OutlineValidation {
    const EXTRA_IMPLICIT_CHARS: [char; 5] = ['°', '•', '◻', '…', '\u{FFFD}'];
    let mut checked = 0usize;
    let implicit_chars = (32u8..=126u8)
        .map(char::from)
        .chain(EXTRA_IMPLICIT_CHARS.into_iter());
    for ch in implicit_chars {
        if let Some(limit) = deadline {
            if checked % OUTLINE_DEADLINE_CHECK_STRIDE == 0 && Instant::now() >= limit {
                return OutlineValidation::TimedOut;
            }
        }
        checked += 1;
        let id = font.glyph_id(ch);
        if id == GlyphId(0) {
            continue;
        }
        if !glyph_fits_atlas_at_render_scale(font, id, font_size_pt, pixels_per_point, atlas_limit)
        {
            return OutlineValidation::Invalid;
        }
    }
    OutlineValidation::Valid
}

fn validate_implicit_egui_glyphs(font: &FontRef<'_>, deadline: Instant) -> OutlineValidation {
    validate_implicit_egui_glyphs_at_scale(
        font,
        IMPLICIT_GLYPH_CHECK_PT,
        IMPLICIT_GLYPH_CHECK_PPP,
        IMPLICIT_GLYPH_MIN_ATLAS_SIDE,
        Some(deadline),
    )
}

/// Validates that a present glyph has a finite, bounded vector outline.
fn probe_glyph(font: &FontRef<'_>, ch: char) -> GlyphProbe {
    let id = font.glyph_id(ch);
    if id == GlyphId(0) {
        return GlyphProbe::Missing;
    }
    let Some(outline) = font.outline_glyph(id.with_scale(PROBE_PX_SCALE)) else {
        return GlyphProbe::InvalidBounds;
    };
    let bounds = outline.px_bounds();
    let width = bounds.width();
    let height = bounds.height();
    if width.is_finite()
        && height.is_finite()
        && width > 0.0
        && height > 0.0
        && width <= MAX_PROBE_OUTLINE_DIM_PX
        && height <= MAX_PROBE_OUTLINE_DIM_PX
    {
        GlyphProbe::Valid
    } else {
        GlyphProbe::InvalidBounds
    }
}

fn validate_font_metrics(
    font: &FontRef<'_>,
    bytes: &[u8],
    face_index: u32,
    deadline: Instant,
) -> OutlineValidation {
    let Some(units_per_em) = font.units_per_em() else {
        return OutlineValidation::Invalid;
    };
    if !units_per_em.is_finite() || !(16.0..=16_384.0).contains(&units_per_em) {
        return OutlineValidation::Invalid;
    }
    let ascent = font.ascent_unscaled();
    let descent = font.descent_unscaled();
    let line_gap = font.line_gap_unscaled();
    if !ascent.is_finite() || !descent.is_finite() || !line_gap.is_finite() {
        return OutlineValidation::Invalid;
    }
    let vertical_span = ascent - descent;
    if !(ascent > 0.0
        && descent <= 0.0
        && vertical_span.is_finite()
        && vertical_span > 0.0
        && (vertical_span / units_per_em) <= 4.0
        && line_gap >= -units_per_em
        && line_gap <= 4.0 * units_per_em)
    {
        return OutlineValidation::Invalid;
    }
    if !has_bounded_sfnt_head_bbox(bytes, face_index, units_per_em) {
        return OutlineValidation::Invalid;
    }
    match validate_parser_computed_outlines(font, units_per_em, deadline) {
        OutlineValidation::Valid => {}
        other => return other,
    }
    validate_implicit_egui_glyphs(font, deadline)
}

/// Inspects probe-script coverage and distinguishes invalid faces from faces
/// whose validation stopped early due to a phase deadline.
fn inspect_coverage(
    font: &FontRef<'_>,
    bytes: &[u8],
    face_index: u32,
    deadline: Instant,
) -> CoverageCheck {
    match validate_font_metrics(font, bytes, face_index, deadline) {
        OutlineValidation::Valid => {}
        OutlineValidation::Invalid => return CoverageCheck::Invalid,
        OutlineValidation::TimedOut => return CoverageCheck::TimedOut,
    }
    let probe_group = |chars: &[char]| -> Option<bool> {
        let mut all_valid = true;
        for &ch in chars {
            match probe_glyph(font, ch) {
                GlyphProbe::Valid => {}
                GlyphProbe::Missing => all_valid = false,
                GlyphProbe::InvalidBounds => return None,
            }
        }
        Some(all_valid)
    };

    let Some(simplified_han) = probe_group(&SIMPLIFIED_HAN_PROBES) else {
        return CoverageCheck::Invalid;
    };
    let Some(traditional_han) = probe_group(&TRADITIONAL_HAN_PROBES) else {
        return CoverageCheck::Invalid;
    };
    let Some(general_han_raw) = probe_group(&GENERAL_HAN_PROBES) else {
        return CoverageCheck::Invalid;
    };
    let Some(kana) = probe_group(&KANA_PROBES) else {
        return CoverageCheck::Invalid;
    };
    let Some(hangul) = probe_group(&HANGUL_PROBES) else {
        return CoverageCheck::Invalid;
    };
    let Some(ascii) = probe_group(&ASCII_PROBES) else {
        return CoverageCheck::Invalid;
    };

    CoverageCheck::Valid(ScriptCoverage {
        simplified_han,
        traditional_han,
        general_han: simplified_han || traditional_han || general_han_raw,
        kana,
        hangul,
        ascii,
    })
}

fn parse_ttc_face_count(bytes: &[u8]) -> u32 {
    if bytes.len() >= 12 && &bytes[0..4] == b"ttcf" {
        let count = u32::from_be_bytes([bytes[8], bytes[9], bytes[10], bytes[11]]);
        count.clamp(1, MAX_COLLECTION_FACES_TO_PROBE)
    } else {
        1
    }
}

fn select_face_from_bytes(bytes: &Arc<[u8]>, face_index: u32, deadline: Instant) -> FaceSelection {
    let Ok(font_ref) = FontRef::try_from_slice_and_index(bytes, face_index) else {
        return FaceSelection::Rejected;
    };
    match inspect_coverage(&font_ref, bytes, face_index, deadline) {
        CoverageCheck::Valid(coverage) if coverage.has_any_cjk() => FaceSelection::Selected(
            LoadedSystemFont {
                bytes: Arc::clone(bytes),
                face_index,
                has_ascii: coverage.ascii,
            },
            coverage,
        ),
        CoverageCheck::Valid(_) | CoverageCheck::Invalid => FaceSelection::Rejected,
        CoverageCheck::TimedOut => FaceSelection::TimedOut,
    }
}

#[derive(Default)]
struct CandidateAttempt {
    completed_indices: Vec<u32>,
    faces: Vec<RetainedFont>,
    deadline_expired: bool,
}

fn probe_candidate_faces(
    face_indices: impl Iterator<Item = u32>,
    locale: PreferredCjkLocale,
    mut select_face: impl FnMut(u32) -> FaceSelection,
    mut on_face_validated: impl FnMut(&[RetainedFont]),
) -> CandidateAttempt {
    let mut attempt = CandidateAttempt::default();
    for face_index in face_indices {
        match select_face(face_index) {
            FaceSelection::Selected(font, coverage) => {
                let score = coverage.score_for_locale(locale);
                // Insert after equal scores to preserve collection order for ties.
                let pos = attempt
                    .faces
                    .partition_point(|face| face.coverage.score_for_locale(locale) >= score);
                attempt.faces.insert(pos, RetainedFont { font, coverage });
                on_face_validated(&attempt.faces);
            }
            FaceSelection::Rejected => {}
            FaceSelection::TimedOut => {
                attempt.deadline_expired = true;
                break;
            }
        }
        attempt.completed_indices.push(face_index);
    }
    attempt
}

#[cfg(test)]
thread_local! {
    static BEFORE_SECOND_COLLECTION_FACE: std::cell::RefCell<Option<Box<dyn FnOnce()>>> =
        const { std::cell::RefCell::new(None) };
}

fn try_load_candidate_with_deadlines(
    candidate: &FontCandidate,
    locale: PreferredCjkLocale,
    reads_remaining: &mut usize,
    read_deadline: Instant,
    validation_deadline: Instant,
    seen_faces: Option<&HashSet<Option<u32>>>,
    mut on_face_validated: impl FnMut(&[RetainedFont]),
) -> CandidateAttempt {
    let expired = || CandidateAttempt {
        deadline_expired: true,
        ..CandidateAttempt::default()
    };
    if *reads_remaining == 0 || Instant::now() >= read_deadline {
        return expired();
    }
    let metadata = fs::metadata(&candidate.path);
    if Instant::now() >= read_deadline {
        return expired();
    }
    let Ok(metadata) = metadata else {
        return CandidateAttempt::default();
    };
    if !metadata.is_file() || metadata.len() == 0 || metadata.len() > MAX_FONT_FILE_BYTES {
        return CandidateAttempt::default();
    }
    *reads_remaining -= 1;
    let Ok(raw) = fs::read(&candidate.path) else {
        return CandidateAttempt::default();
    };
    let bytes: Arc<[u8]> = Arc::from(raw);
    let face_count = if candidate.face_index.is_some() {
        1
    } else {
        parse_ttc_face_count(&bytes)
    };
    let face_indices = (0..face_count)
        .map(|index| candidate.face_index.unwrap_or(index))
        .filter(|&index| !seen_faces.is_some_and(|seen| seen.contains(&Some(index))));
    probe_candidate_faces(
        face_indices,
        locale,
        |index| {
            #[cfg(test)]
            if face_count > 1 && index == 1 {
                BEFORE_SECOND_COLLECTION_FACE.with(|hook| {
                    if let Some(hook) = hook.take() {
                        hook();
                    }
                });
            }
            if candidate.face_index.is_none() && Instant::now() >= validation_deadline {
                FaceSelection::TimedOut
            } else {
                select_face_from_bytes(&bytes, index, validation_deadline)
            }
        },
        |faces| {
            if face_count > 1 {
                on_face_validated(faces);
            }
        },
    )
}

#[derive(Clone, Default)]
struct SelectorSnapshot {
    loaded: Vec<RetainedFont>,
    evicted_reserve: Vec<RetainedFont>,
    general_han_fallback: Option<RetainedFont>,
}

struct FontSelector {
    locale: PreferredCjkLocale,
    seen: HashMap<PathBuf, HashSet<Option<u32>>>,
    loaded: Vec<RetainedFont>,
    evicted_reserve: Vec<RetainedFont>,
    general_han_fallback: Option<RetainedFont>,
    reads_remaining: usize,
    snapshot: Option<Arc<Mutex<SelectorSnapshot>>>,
}

impl FontSelector {
    fn new(locale: PreferredCjkLocale) -> Self {
        Self::with_snapshot(locale, None)
    }

    fn with_snapshot(
        locale: PreferredCjkLocale,
        snapshot: Option<Arc<Mutex<SelectorSnapshot>>>,
    ) -> Self {
        Self {
            locale,
            seen: HashMap::new(),
            loaded: Vec::new(),
            evicted_reserve: Vec::new(),
            general_han_fallback: None,
            reads_remaining: MAX_CANDIDATE_FILE_READS,
            snapshot,
        }
    }

    fn publish_snapshot(&self) {
        if let Some(snapshot) = &self.snapshot {
            if let Ok(mut guard) = snapshot.lock() {
                guard.loaded = self.loaded.clone();
                guard.evicted_reserve = self.evicted_reserve.clone();
                guard.general_han_fallback = self.general_han_fallback.clone();
            }
        }
    }

    fn publish_collection_progress(&self, faces: &[RetainedFont]) {
        let Some(snapshot) = &self.snapshot else {
            return;
        };
        // Replay the sorted prefix from the pre-collection state: a newly
        // validated higher-scoring face may need to precede earlier ones.
        let mut provisional = Self {
            loaded: self.loaded.clone(),
            evicted_reserve: self.evicted_reserve.clone(),
            general_han_fallback: self.general_han_fallback.clone(),
            snapshot: Some(Arc::clone(snapshot)),
            ..Self::new(self.locale)
        };
        for item in faces {
            provisional.accept_loaded(item.font.clone(), item.coverage);
        }
        provisional.publish_snapshot();
    }

    fn covered(&self) -> ScriptCoverage {
        self.loaded
            .iter()
            .fold(ScriptCoverage::default(), |acc, item| {
                acc.union(item.coverage)
            })
    }

    fn is_complete(&self) -> bool {
        self.covered().covers_all_cjk_scripts(self.locale) || self.reads_remaining == 0
    }

    fn has_primary_han(&self) -> bool {
        let covered = self.covered();
        if self.locale.prefers_traditional_han() {
            covered.traditional_han && covered.simplified_han
        } else {
            covered.simplified_han
        }
    }

    fn prune_evicted_reserve(&mut self) {
        if self.loaded.len() == MAX_LOADED_FALLBACK_FONTS {
            let covered = self.covered();
            self.evicted_reserve
                .retain(|face| face.coverage.adds_cjk_coverage(covered));
        }
    }

    fn reserve_evicted_face(&mut self, evicted: RetainedFont) {
        let covered = self
            .evicted_reserve
            .iter()
            .fold(self.covered(), |coverage, face| {
                coverage.union(face.coverage)
            });
        if self.evicted_reserve.len() < MAX_EVICTED_RESERVE
            && evicted.coverage.adds_cjk_coverage(covered)
        {
            self.evicted_reserve.push(evicted);
            self.evicted_reserve
                .sort_by_key(|face| Reverse(face.coverage.score_for_locale(self.locale)));
        }
    }

    fn restore_evicted_faces(&mut self) {
        while self.loaded.len() < MAX_LOADED_FALLBACK_FONTS {
            let covered = self.covered();
            let Some(index) = self
                .evicted_reserve
                .iter()
                .position(|face| face.coverage.adds_cjk_coverage(covered))
            else {
                break;
            };
            let face = self.evicted_reserve.remove(index);
            if let Err(face) = self.insert_script_face(face, covered) {
                self.loaded.push(face);
            }
        }
        self.prune_evicted_reserve();
    }

    /// Evicts a fallback when the selector exceeds `MAX_LOADED_FALLBACK_FONTS`,
    /// protecting locale-essential script **coverage** (not a specific face index)
    /// and choosing the removal that preserves the highest union script coverage,
    /// breaking ties by evicting the lowest-priority trailing face.
    fn evict_lowest_priority(&mut self) {
        while self.loaded.len() > MAX_LOADED_FALLBACK_FONTS {
            let cur = self.covered();
            let must_keep_tc = self.locale.prefers_traditional_han() && cur.traditional_han;
            let must_keep_sc = cur.simplified_han;
            let must_keep_ja_kana = self.locale == PreferredCjkLocale::Ja && cur.kana;
            let must_keep_ko_hangul = self.locale == PreferredCjkLocale::Ko && cur.hangul;

            let mut best_evict_idx = self.loaded.len() - 1;
            let mut best_rank: (bool, u32) = (false, 0);
            let mut initialized = false;

            for candidate_idx in (0..self.loaded.len()).rev() {
                let remaining_cov = self
                    .loaded
                    .iter()
                    .enumerate()
                    .filter(|&(idx, _)| idx != candidate_idx)
                    .fold(ScriptCoverage::default(), |acc, (_, item)| {
                        acc.union(item.coverage)
                    });
                let preserves_required = (!must_keep_tc || remaining_cov.traditional_han)
                    && (!must_keep_sc || remaining_cov.simplified_han)
                    && (!must_keep_ja_kana || remaining_cov.kana)
                    && (!must_keep_ko_hangul || remaining_cov.hangul);
                let rank = (
                    preserves_required,
                    remaining_cov.distinct_cjk_script_weight(self.locale),
                );
                // Iterate from the back and strictly improve (`>`), so ties
                // naturally prefer evicting the rightmost (lowest-priority) face.
                if !initialized || rank > best_rank {
                    initialized = true;
                    best_rank = rank;
                    best_evict_idx = candidate_idx;
                }
            }
            let evicted = self.loaded.remove(best_evict_idx);
            self.prune_evicted_reserve();
            self.reserve_evicted_face(evicted);
        }
        self.prune_evicted_reserve();
    }

    fn consolidate_loaded(&mut self, candidate: &RetainedFont, covered: ScriptCoverage) -> bool {
        let target = covered.union(candidate.coverage).cjk_only();
        // At most three loaded faces: try every subset, preferring the smallest
        // one, then ASCII coverage and earlier faces among CJK-equivalent subsets.
        let keep = (0..1usize << self.loaded.len())
            .filter(|mask| (mask.count_ones() as usize) + 1 < self.loaded.len())
            .filter_map(|mask| {
                let remaining = self
                    .loaded
                    .iter()
                    .enumerate()
                    .filter(|(idx, _)| mask & (1 << idx) != 0)
                    .fold(candidate.coverage, |acc, (_, item)| {
                        acc.union(item.coverage)
                    });
                (remaining.cjk_only() == target).then_some((mask, remaining.ascii))
            })
            .min_by_key(|(mask, ascii)| (mask.count_ones(), Reverse(*ascii), *mask));
        let Some((keep, _)) = keep else {
            return false;
        };

        let mut idx = 0;
        self.loaded.retain(|_| {
            let retained = keep & (1 << idx) != 0;
            idx += 1;
            retained
        });
        self.loaded.push(candidate.clone());
        self.loaded.sort_by_key(|item| {
            let coverage = item.coverage;
            match self.locale {
                PreferredCjkLocale::ZhTw | PreferredCjkLocale::ZhHk if coverage.traditional_han => {
                    0
                }
                PreferredCjkLocale::ZhTw | PreferredCjkLocale::ZhHk if coverage.simplified_han => 1,
                PreferredCjkLocale::ZhCn if coverage.simplified_han => 0,
                PreferredCjkLocale::Ja if coverage.kana => 0,
                PreferredCjkLocale::Ko if coverage.hangul => 0,
                _ => 2,
            }
        });
        true
    }

    fn insert_script_face(
        &mut self,
        retained: RetainedFont,
        cur: ScriptCoverage,
    ) -> Result<(), RetainedFont> {
        let coverage = retained.coverage;
        let adds_traditional_han = self.locale.prefers_traditional_han()
            && !cur.traditional_han
            && coverage.traditional_han;
        let adds_simplified_han = !cur.simplified_han && coverage.simplified_han;
        let adds_kana = !cur.kana && coverage.kana;
        let adds_hangul = !cur.hangul && coverage.hangul;

        let insert_pos = if adds_traditional_han {
            0
        } else if adds_simplified_han {
            if self.locale.prefers_simplified_han_first() {
                0
            } else if self.locale.prefers_traditional_han() {
                usize::from(cur.traditional_han)
            } else if self.loaded.len() < MAX_LOADED_FALLBACK_FONTS {
                self.loaded.len()
            } else {
                1
            }
        } else if adds_kana || adds_hangul {
            let promote_front = (self.locale == PreferredCjkLocale::Ja && adds_kana)
                || (self.locale == PreferredCjkLocale::Ko && adds_hangul);
            if promote_front || (self.locale.prefers_traditional_han() && coverage.traditional_han)
            {
                0
            } else if self.locale.prefers_traditional_han() && coverage.simplified_han {
                self.loaded
                    .iter()
                    .take_while(|r| r.coverage.traditional_han)
                    .count()
            } else {
                self.loaded.len()
            }
        } else {
            return Err(retained);
        };
        self.loaded.insert(insert_pos, retained);
        Ok(())
    }

    fn accept_loaded(&mut self, font: LoadedSystemFont, coverage: ScriptCoverage) {
        let cur = self.covered();
        if let Err(retained) = self.insert_script_face(RetainedFont { font, coverage }, cur) {
            if self.consolidate_loaded(&retained, cur) {
                self.restore_evicted_faces();
            } else if !cur.general_han
                && coverage.general_han
                && self.general_han_fallback.is_none()
            {
                self.general_han_fallback = Some(retained);
            }
        } else {
            self.evict_lowest_priority();
        }
    }

    fn apply_candidate_attempt(
        &mut self,
        path: PathBuf,
        requested_index: Option<u32>,
        attempt: CandidateAttempt,
    ) {
        if !attempt.deadline_expired || !attempt.completed_indices.is_empty() {
            let seen_faces = self.seen.entry(path).or_default();
            seen_faces.extend(attempt.completed_indices.into_iter().map(Some));
            // A partial collection probe leaves the path-wide marker unset so
            // a later pass can validate the remaining indices.
            if !attempt.deadline_expired {
                seen_faces.insert(requested_index);
            }
        }
        if !attempt.faces.is_empty() {
            // Do not overwrite the provisional snapshot with a smaller prefix.
            for item in attempt.faces {
                self.accept_loaded(item.font, item.coverage);
            }
            self.publish_snapshot();
        }
    }

    fn consider_candidates_with_deadlines(
        &mut self,
        candidates: &[FontCandidate],
        read_deadline: Instant,
        validation_deadline: Instant,
        min_reads_to_reserve: usize,
    ) {
        for candidate in candidates {
            if self.is_complete()
                || self.reads_remaining <= min_reads_to_reserve
                || Instant::now() >= read_deadline
            {
                break;
            }
            let dedup_path =
                fs::canonicalize(&candidate.path).unwrap_or_else(|_| candidate.path.clone());
            // Do not mark the candidate seen if canonicalize crossed the deadline
            // before we even attempted to open or validate it.
            if Instant::now() >= read_deadline {
                break;
            }
            let seen_faces = self.seen.get(&dedup_path);
            if seen_faces.is_some_and(|seen| seen.contains(&candidate.face_index)) {
                continue;
            }

            let mut reads_remaining = self.reads_remaining;
            let attempt = try_load_candidate_with_deadlines(
                candidate,
                self.locale,
                &mut reads_remaining,
                read_deadline,
                validation_deadline,
                seen_faces,
                |faces| self.publish_collection_progress(faces),
            );
            self.reads_remaining = reads_remaining;
            let deadline_expired = attempt.deadline_expired;
            self.apply_candidate_attempt(dedup_path, candidate.face_index, attempt);
            if deadline_expired {
                break;
            }
        }
    }

    fn consider_candidates(
        &mut self,
        candidates: &[FontCandidate],
        deadline: Instant,
        min_reads_to_reserve: usize,
    ) {
        self.consider_candidates_with_deadlines(
            candidates,
            deadline,
            deadline,
            min_reads_to_reserve,
        );
    }

    fn consider_directories(&mut self, roots: &[PathBuf], deadline: Instant) {
        if !self.is_complete() && Instant::now() < deadline {
            let scanned = scan_font_directories(roots, deadline);
            self.consider_candidates(&scanned, deadline, 0);
        }
    }

    fn finish_snapshot(mut self) -> SelectorSnapshot {
        let cur = self.covered();
        if !cur.simplified_han && !cur.general_han {
            if let Some(fallback) = self.general_han_fallback.take() {
                if self.locale.prefers_simplified_han_first()
                    || self.locale.prefers_traditional_han()
                {
                    self.loaded.insert(0, fallback);
                } else {
                    self.loaded.push(fallback);
                }
                self.evict_lowest_priority();
                self.publish_snapshot();
            }
        }
        SelectorSnapshot {
            loaded: self.loaded,
            evicted_reserve: self.evicted_reserve,
            general_han_fallback: self.general_han_fallback,
        }
    }

    fn finish(self) -> Vec<LoadedSystemFont> {
        self.finish_snapshot()
            .loaded
            .into_iter()
            .map(|r| r.font)
            .collect()
    }
}

struct PrimaryDiscoveryResult {
    selection: SelectorSnapshot,
    has_primary_han: bool,
    static_completed: bool,
}

fn merge_retained_fonts(
    locale: PreferredCjkLocale,
    primary: SelectorSnapshot,
    static_fallback: SelectorSnapshot,
) -> Vec<LoadedSystemFont> {
    let mut selector = FontSelector::new(locale);
    for item in primary.loaded {
        selector.accept_loaded(item.font, item.coverage);
    }
    // Restore the primary pending general-Han fallback BEFORE replaying static
    // results so an equally ranked static general-Han face never displaces it;
    // selector.finish() still supersedes it if static finds preferred Han.
    if let Some(fallback) = primary.general_han_fallback {
        selector.accept_loaded(fallback.font, fallback.coverage);
    }
    for item in primary.evicted_reserve {
        selector.reserve_evicted_face(item);
    }
    selector.restore_evicted_faces();
    for item in static_fallback
        .loaded
        .into_iter()
        .chain(static_fallback.general_han_fallback)
    {
        selector.accept_loaded(item.font, item.coverage);
    }
    for item in static_fallback.evicted_reserve {
        selector.reserve_evicted_face(item);
    }
    selector.restore_evicted_faces();
    selector.finish()
}

/// Runs a bounded task on a fresh worker thread with a hard wall-clock budget.
fn run_bounded_worker<T, F>(thread_name: &str, budget: Duration, work: F) -> Option<T>
where
    T: Send + 'static,
    F: FnOnce(Instant) -> T + Send + 'static,
{
    if budget.is_zero() {
        return None;
    }
    let deadline = Instant::now() + budget;
    let (tx, rx) = mpsc::channel();
    let spawn = thread::Builder::new()
        .name(thread_name.to_string())
        .spawn(move || {
            let _ = tx.send(work(deadline));
        });
    if spawn.is_err() {
        return None;
    }
    rx.recv_timeout(budget).ok()
}

/// Runs primary discovery with a strict wall-clock budget while reserving an
/// independent time slice for static system font fallback. Both workers publish
/// validated faces into separate snapshots so a stalled worker's results can
/// still be merged using the same locale priorities.
fn run_discovery_with_static_fallback<P, S>(
    locale: PreferredCjkLocale,
    total_budget: Duration,
    static_reserve: Duration,
    primary_work: P,
    static_work: S,
) -> Vec<LoadedSystemFont>
where
    P: FnOnce(Instant, Arc<Mutex<SelectorSnapshot>>) -> PrimaryDiscoveryResult + Send + 'static,
    S: FnOnce(Instant, Arc<Mutex<SelectorSnapshot>>) -> SelectorSnapshot + Send + 'static,
{
    let total_deadline = Instant::now() + total_budget;
    let primary_budget = total_budget.saturating_sub(static_reserve);
    let primary_snapshot = Arc::new(Mutex::new(SelectorSnapshot::default()));
    let snapshot_for_worker = Arc::clone(&primary_snapshot);

    let primary_res = run_bounded_worker("alice-font-discovery", primary_budget, move |deadline| {
        primary_work(deadline, snapshot_for_worker)
    });

    let (primary, needs_static) = match primary_res {
        Some(res)
            if res.has_primary_han
                || (res.static_completed && !res.selection.loaded.is_empty()) =>
        {
            return res.selection.loaded.into_iter().map(|r| r.font).collect();
        }
        Some(res) => (res.selection, !res.static_completed),
        None => (
            primary_snapshot
                .lock()
                .map(|guard| guard.clone())
                .unwrap_or_default(),
            true,
        ),
    };

    let static_fallback = if needs_static {
        let remaining = total_deadline.saturating_duration_since(Instant::now());
        let static_snapshot = Arc::new(Mutex::new(SelectorSnapshot::default()));
        let snapshot_for_worker = Arc::clone(&static_snapshot);
        run_bounded_worker("alice-font-static", remaining, move |deadline| {
            static_work(deadline, snapshot_for_worker)
        })
        .unwrap_or_else(|| {
            // With no time or a failed spawn, this snapshot is still empty.
            static_snapshot
                .lock()
                .map(|guard| guard.clone())
                .unwrap_or_default()
        })
    } else {
        SelectorSnapshot::default()
    };
    merge_retained_fonts(locale, primary, static_fallback)
}

fn discover_static_fonts_only(
    locale: PreferredCjkLocale,
    deadline: Instant,
    snapshot: Arc<Mutex<SelectorSnapshot>>,
) -> SelectorSnapshot {
    let mut selector = FontSelector::with_snapshot(locale, Some(snapshot));
    let static_candidates = platform_static_candidates();
    selector.consider_candidates(&static_candidates, deadline, 0);
    selector.finish_snapshot()
}

fn discover_and_load_system_fonts() -> Vec<LoadedSystemFont> {
    #[cfg(all(unix, not(target_os = "macos")))]
    let locale = PreferredCjkLocale::from_locale(active_locale().as_deref());
    #[cfg(not(all(unix, not(target_os = "macos"))))]
    let locale = PreferredCjkLocale::ZhCn;

    run_discovery_with_static_fallback(
        locale,
        DISCOVERY_STARTUP_BUDGET,
        STATIC_FALLBACK_TIME_RESERVE,
        move |deadline, snapshot| discover_primary_system_fonts(locale, deadline, snapshot),
        move |deadline, snapshot| discover_static_fonts_only(locale, deadline, snapshot),
    )
}

fn discover_primary_system_fonts(
    locale: PreferredCjkLocale,
    deadline: Instant,
    snapshot: Arc<Mutex<SelectorSnapshot>>,
) -> PrimaryDiscoveryResult {
    let mut selector = FontSelector::with_snapshot(locale, Some(snapshot));
    let mut static_candidates_completed = false;

    #[cfg(all(unix, not(target_os = "macos")))]
    {
        let primary_pattern = locale.fontconfig_pattern();
        let primary_phase_reserve = Duration::from_millis(200);
        let primary_deadline = deadline
            .checked_sub(primary_phase_reserve)
            .unwrap_or(deadline);
        if let Some(fc_primary) = query_fc_match_with_deadline(
            primary_pattern,
            primary_deadline,
            FC_MATCH_PRIMARY_TIMEOUT,
        ) {
            selector.consider_candidates(
                &fc_primary,
                primary_deadline,
                STATIC_FALLBACK_RESERVED_READS,
            );
        }

        // Before spending budget on secondary Fontconfig queries (ja/ko/zh-cn),
        // try known static system paths whenever primary Han is not yet ready so
        // slow Fontconfig helpers or candidate probes never starve known fonts.
        if !selector.has_primary_han() && !selector.is_complete() && Instant::now() < deadline {
            let static_candidates = platform_static_candidates();
            selector.consider_candidates(&static_candidates, deadline, 0);
            if Instant::now() < deadline {
                static_candidates_completed = true;
            }
        }

        let secondary_deadline = if static_candidates_completed {
            deadline
        } else {
            deadline
                .checked_sub(primary_phase_reserve)
                .unwrap_or(deadline)
        };
        let secondary_read_reserve = if static_candidates_completed {
            0
        } else {
            STATIC_FALLBACK_RESERVED_READS
        };

        if !selector.is_complete()
            && Instant::now() < secondary_deadline
            && !selector.covered().simplified_han
            && primary_pattern != "sans-serif:lang=zh-cn"
        {
            if let Some(fc_zh) = query_fc_match_with_deadline(
                "sans-serif:lang=zh-cn",
                secondary_deadline,
                FC_MATCH_SECONDARY_TIMEOUT,
            ) {
                selector.consider_candidates(&fc_zh, secondary_deadline, secondary_read_reserve);
            }
        }
        if !selector.is_complete()
            && Instant::now() < secondary_deadline
            && !selector.covered().kana
        {
            if let Some(fc_ja) = query_fc_match_with_deadline(
                "sans-serif:lang=ja",
                secondary_deadline,
                FC_MATCH_SECONDARY_TIMEOUT,
            ) {
                selector.consider_candidates(&fc_ja, secondary_deadline, secondary_read_reserve);
            }
        }
        if !selector.is_complete()
            && Instant::now() < secondary_deadline
            && !selector.covered().hangul
        {
            if let Some(fc_ko) = query_fc_match_with_deadline(
                "sans-serif:lang=ko",
                secondary_deadline,
                FC_MATCH_SECONDARY_TIMEOUT,
            ) {
                selector.consider_candidates(&fc_ko, secondary_deadline, secondary_read_reserve);
            }
        }
    }

    if !static_candidates_completed && !selector.is_complete() && Instant::now() < deadline {
        let static_candidates = platform_static_candidates();
        selector.consider_candidates(&static_candidates, deadline, 0);
        if Instant::now() < deadline {
            static_candidates_completed = true;
        }
    }

    // Directory discovery runs after static candidates, inside the primary
    // worker's deadline; the separate static fallback time reserve stays intact.
    selector.consider_directories(&platform_font_roots(), deadline);

    let has_primary_han = selector.has_primary_han();
    PrimaryDiscoveryResult {
        selection: selector.finish_snapshot(),
        has_primary_han,
        static_completed: static_candidates_completed,
    }
}

#[cfg(all(unix, not(target_os = "macos")))]
fn active_locale() -> Option<String> {
    for key in ["LC_ALL", "LC_CTYPE", "LANG"] {
        if let Ok(value) = std::env::var(key) {
            let trimmed = value.trim();
            if !trimmed.is_empty() {
                return Some(trimmed.to_string());
            }
        }
    }
    None
}

/// Runs a helper command with a strict deadline without spawning a background
/// reader thread or leaking a pipe: stdout is captured into an unlinked
/// temporary file, so EOF is immediate once the helper exits (even if a
/// descendant still holds the inherited stdout FD) and closing our file handle
/// on timeout leaves zero leaked threads or pipes.
#[cfg(all(unix, not(target_os = "macos")))]
fn run_command_stdout_with_timeout(
    program: &str,
    args: &[&str],
    timeout: Duration,
) -> Result<Option<Vec<u8>>, std::io::Error> {
    let deadline = Instant::now() + timeout;
    let mut capture = tempfile::tempfile()?;
    let child_stdout = capture.try_clone()?;

    let mut child = Command::new(program)
        .args(args)
        .stdin(Stdio::null())
        .stdout(Stdio::from(child_stdout))
        .stderr(Stdio::null())
        .spawn()?;

    let status = loop {
        match child.try_wait() {
            Ok(Some(status)) => break Some(status),
            Ok(None) => {
                let now = Instant::now();
                if now >= deadline {
                    let _ = child.kill();
                    let _ = child.wait();
                    break None;
                }
                thread::sleep(COMMAND_WAIT_POLL_INTERVAL.min(deadline - now));
            }
            Err(_) => {
                let _ = child.kill();
                let _ = child.wait();
                break None;
            }
        }
    };

    match status {
        Some(status) if status.success() => {
            capture.seek(SeekFrom::Start(0))?;
            let mut buf = Vec::new();
            capture
                .take(MAX_FC_MATCH_OUTPUT_BYTES as u64)
                .read_to_end(&mut buf)?;
            Ok(Some(buf))
        }
        _ => Ok(None),
    }
}

#[cfg(all(unix, not(target_os = "macos")))]
fn query_fc_match_with_deadline(
    pattern: &str,
    deadline: Instant,
    max_call_timeout: Duration,
) -> Option<Vec<FontCandidate>> {
    let remaining = deadline.checked_duration_since(Instant::now())?;
    if remaining.is_zero() {
        return None;
    }
    let timeout = remaining.min(max_call_timeout);
    for binary in ["fc-match", "/usr/bin/fc-match"] {
        match run_command_stdout_with_timeout(
            binary,
            &["-s", "-f", "%{file}\t%{index}\n", pattern],
            timeout,
        ) {
            Ok(Some(stdout)) => return Some(parse_fc_match_output_bytes(&stdout)),
            Ok(None) => return None,
            Err(err) if err.kind() == std::io::ErrorKind::NotFound => continue,
            Err(_) => return None,
        }
    }
    None
}

#[cfg(all(unix, not(target_os = "macos")))]
fn parse_fc_match_output_bytes(bytes: &[u8]) -> Vec<FontCandidate> {
    let mut results = Vec::new();
    for raw_line in bytes.split(|&b| b == b'\n') {
        if results.len() >= MAX_FC_MATCH_CANDIDATES {
            break;
        }
        let line = raw_line.strip_suffix(b"\r").unwrap_or(raw_line);
        if line.is_empty() {
            continue;
        }
        let Some(tab_pos) = line.iter().rposition(|&b| b == b'\t') else {
            continue;
        };
        let path_bytes = &line[..tab_pos];
        let index_bytes = &line[tab_pos + 1..];
        if path_bytes.is_empty() {
            continue;
        }
        let path = PathBuf::from(OsStr::from_bytes(path_bytes));
        if !path.is_absolute() {
            continue;
        }
        let face_index = std::str::from_utf8(index_bytes)
            .ok()
            .and_then(|s| s.trim().parse::<u32>().ok())
            .unwrap_or(0);
        results.push(FontCandidate::with_index(path, face_index));
    }
    results
}

fn platform_font_roots() -> Vec<PathBuf> {
    let mut roots = Vec::new();
    #[cfg(target_os = "windows")]
    {
        if let Some(windows_dir) = std::env::var_os("WINDIR") {
            roots.push(PathBuf::from(windows_dir).join("Fonts"));
        }
        if let Some(local_app_data) = std::env::var_os("LOCALAPPDATA") {
            roots.push(
                PathBuf::from(local_app_data)
                    .join("Microsoft")
                    .join("Windows")
                    .join("Fonts"),
            );
        }
    }
    #[cfg(target_os = "macos")]
    {
        if let Some(home) = std::env::var_os("HOME") {
            roots.push(PathBuf::from(home).join("Library").join("Fonts"));
        }
        roots.push(PathBuf::from("/Library/Fonts"));
        roots.push(PathBuf::from("/System/Library/Fonts"));
    }
    #[cfg(all(unix, not(target_os = "macos")))]
    {
        if let Some(xdg_data_home) = std::env::var_os("XDG_DATA_HOME") {
            if !xdg_data_home.is_empty() {
                roots.push(PathBuf::from(xdg_data_home).join("fonts"));
            }
        }
        if let Some(home) = std::env::var_os("HOME") {
            let home_path = PathBuf::from(home);
            roots.push(home_path.join(".local/share/fonts"));
            roots.push(home_path.join(".fonts"));
        }
        // Flatpak mounts host fonts under /run/host.
        roots.push(PathBuf::from("/run/host/user-fonts"));
        roots.push(PathBuf::from("/run/host/fonts"));
        roots.push(PathBuf::from("/usr/local/share/fonts"));
        roots.push(PathBuf::from("/usr/share/fonts"));
    }
    roots
}

fn platform_static_candidates() -> Vec<FontCandidate> {
    let mut candidates = Vec::new();
    #[cfg(target_os = "windows")]
    {
        for root in platform_font_roots() {
            for (rel, index) in [
                ("msyh.ttc", 0),
                ("simhei.ttf", 0),
                ("simsun.ttc", 0),
                ("YuGothR.ttc", 0),
                ("meiryo.ttc", 0),
                ("malgun.ttf", 0),
            ] {
                candidates.push(FontCandidate::with_index(root.join(rel), index));
            }
        }
    }
    #[cfg(target_os = "macos")]
    {
        for (path, index) in [
            ("/System/Library/Fonts/PingFang.ttc", 2),
            ("/System/Library/Fonts/PingFang.ttc", 0),
            ("/System/Library/Fonts/Hiragino Sans GB.ttc", 0),
            ("/System/Library/Fonts/STHeiti Medium.ttc", 0),
            ("/System/Library/Fonts/Supplemental/Arial Unicode.ttf", 0),
        ] {
            candidates.push(FontCandidate::with_index(path, index));
        }
    }
    #[cfg(all(unix, not(target_os = "macos")))]
    {
        let relative_entries: &[(&str, u32)] = &[
            // Arch / CachyOS / Manjaro
            ("noto-cjk/NotoSansCJK-Regular.ttc", 2),
            ("noto-cjk/NotoSansCJK-Regular.ttc", 0),
            ("TTF/msyh.ttc", 0),
            ("wenquanyi/wqy-zenhei/wqy-zenhei.ttc", 0),
            ("wenquanyi/wqy-microhei/wqy-microhei.ttc", 0),
            // Debian / Ubuntu
            ("opentype/noto/NotoSansCJK-Regular.ttc", 2),
            ("opentype/noto/NotoSansCJK-Regular.ttc", 0),
            ("truetype/wqy/wqy-zenhei.ttc", 0),
            ("truetype/wqy/wqy-microhei.ttc", 0),
            // Fedora / RHEL / openSUSE
            ("google-noto-cjk/NotoSansCJK-Regular.ttc", 2),
            ("google-noto-cjk/NotoSansCJK-Regular.ttc", 0),
            ("google-noto-sans-cjk-vf-fonts/NotoSansCJK-VF.ttc", 2),
            ("google-noto-sans-cjk-vf-fonts/NotoSansCJK-VF.ttc", 0),
            ("adobe-source-han-sans/SourceHanSansCN-Regular.otf", 0),
            ("opentype/source-han-sans/SourceHanSansCN-Regular.otf", 0),
            ("noto/NotoSansCJKsc-Regular.otf", 0),
            // Custom Chinese font folders
            ("中文/思源黑体宋体/SourceHanSansCN-Regular.otf", 0),
            ("中文/Noto/NotoSansCJKsc-VF.ttf", 0),
        ];
        for root in platform_font_roots() {
            for &(rel, index) in relative_entries {
                candidates.push(FontCandidate::with_index(root.join(rel), index));
            }
        }
    }
    candidates
}

fn is_supported_font_extension(path: &Path) -> bool {
    path.extension()
        .and_then(|ext| ext.to_str())
        .map(|ext| {
            matches!(
                ext.to_ascii_lowercase().as_str(),
                "ttf" | "otf" | "ttc" | "otc"
            )
        })
        .unwrap_or(false)
}

fn cjk_filename_priority(path: &Path) -> u8 {
    let lower = path
        .file_name()
        .and_then(|name| name.to_str())
        .unwrap_or("")
        .to_ascii_lowercase();
    if lower.contains("notosanscjk")
        || lower.contains("sourcehansans")
        || lower.contains("msyh")
        || lower.contains("pingfang")
        || lower.contains("wqy")
        || lower.contains("wenquanyi")
        || lower.contains("sarasa")
        || lower.contains("harmonyos")
        || lower.contains("lxgw")
        || lower.contains("simhei")
        || lower.contains("yahei")
    {
        0
    } else if lower.contains("cjk")
        || lower.contains("han")
        || lower.contains("hei")
        || lower.contains("song")
        || lower.contains("gothic")
        || lower.contains("malgun")
        || lower.contains("hiragino")
    {
        1
    } else {
        2
    }
}

fn cjk_dir_priority(path: &Path) -> u8 {
    let name = path
        .file_name()
        .and_then(|name| name.to_str())
        .unwrap_or("");
    let lower = name.to_ascii_lowercase();
    if lower.contains("cjk")
        || lower.contains("wqy")
        || lower.contains("wenquanyi")
        || lower.contains("source-han")
        || lower.contains("sourcehan")
        || lower.contains("chinese")
        || name.contains("中文")
    {
        0
    } else if matches!(lower.as_str(), "opentype" | "truetype" | "ttf" | "otf")
        || lower.contains("han")
        || lower.contains("sarasa")
    {
        1
    } else {
        2
    }
}

fn scan_font_directories(roots: &[PathBuf], deadline: Instant) -> Vec<FontCandidate> {
    let mut visited_dirs = HashSet::<PathBuf>::new();
    let mut stack: Vec<(PathBuf, usize)> =
        roots.iter().rev().cloned().map(|root| (root, 0)).collect();
    let mut discovered: Vec<(u8, PathBuf)> = Vec::new();
    let mut inspected_entries = 0usize;

    while let Some((dir, depth)) = stack.pop() {
        if depth > MAX_SCAN_DEPTH
            || inspected_entries >= MAX_SCAN_ENTRIES
            || Instant::now() >= deadline
        {
            break;
        }
        let Ok(canonical_dir) = fs::canonicalize(&dir) else {
            continue;
        };
        if !visited_dirs.insert(canonical_dir) {
            continue;
        }
        let Ok(entries) = fs::read_dir(&dir) else {
            continue;
        };
        let mut child_dirs: Vec<(u8, PathBuf)> = Vec::new();
        for entry in entries.flatten() {
            if inspected_entries >= MAX_SCAN_ENTRIES || Instant::now() >= deadline {
                break;
            }
            inspected_entries += 1;
            let path = entry.path();
            let Ok(meta) = fs::metadata(&path) else {
                continue;
            };
            if meta.is_dir() {
                if depth < MAX_SCAN_DEPTH {
                    child_dirs.push((cjk_dir_priority(&path), path));
                }
            } else if meta.is_file() && is_supported_font_extension(&path) {
                discovered.push((cjk_filename_priority(&path), path));
            }
        }
        child_dirs.sort_by(|a, b| a.0.cmp(&b.0).then_with(|| a.1.cmp(&b.1)));
        for (_, child_dir) in child_dirs.into_iter().rev() {
            stack.push((child_dir, depth + 1));
        }
    }

    discovered.sort_by(|a, b| a.0.cmp(&b.0).then_with(|| a.1.cmp(&b.1)));
    discovered
        .into_iter()
        .map(|(_, path)| {
            let is_collection = path
                .extension()
                .and_then(|e| e.to_str())
                .map(|e| matches!(e.to_ascii_lowercase().as_str(), "ttc" | "otc"))
                .unwrap_or(false);
            if is_collection {
                FontCandidate::any_face(path)
            } else {
                FontCandidate::with_index(path, 0)
            }
        })
        .collect()
}

#[cfg(test)]
mod tests {
    use super::*;

    fn put_u16(buf: &mut Vec<u8>, v: u16) {
        buf.extend_from_slice(&v.to_be_bytes());
    }

    fn put_i16(buf: &mut Vec<u8>, v: i16) {
        buf.extend_from_slice(&v.to_be_bytes());
    }

    fn put_u32(buf: &mut Vec<u8>, v: u32) {
        buf.extend_from_slice(&v.to_be_bytes());
    }

    fn build_rect_glyph(width: i16, height: i16, header_bbox_extent: i16) -> Vec<u8> {
        let mut g = Vec::new();
        put_i16(&mut g, 1); // numberOfContours
        put_i16(&mut g, 50); // xMin (potentially falsified)
        put_i16(&mut g, 0); // yMin
        put_i16(&mut g, 50i16.saturating_add(header_bbox_extent)); // xMax
        put_i16(&mut g, header_bbox_extent); // yMax
        put_u16(&mut g, 3); // endPtsOfContours[0] = 3 (4 points)
        put_u16(&mut g, 0); // instructionLength
        g.extend_from_slice(&[0x01, 0x01, 0x01, 0x01]);
        put_i16(&mut g, 50);
        put_i16(&mut g, width);
        put_i16(&mut g, 0);
        put_i16(&mut g, -width);
        put_i16(&mut g, 0);
        put_i16(&mut g, 0);
        put_i16(&mut g, height);
        put_i16(&mut g, 0);
        while g.len() % 4 != 0 {
            g.push(0);
        }
        g
    }

    /// Builds a minimal valid TrueType font with per-glyph rectangular outline
    /// extents `(char, width, height)` in font units (`unitsPerEm = 1000`) and
    /// configurable `hhea` ascent/descent. When `override_boxes` is `Some(v)`,
    /// BOTH `head` global bbox AND every `glyf` header bbox claim `v`.
    fn build_minimal_ttf_with_metrics(
        glyphs: &[(char, i16, i16)],
        ascent: i16,
        descent: i16,
        override_boxes: Option<i16>,
    ) -> Vec<u8> {
        let mut seen_codes = HashSet::new();
        let mut ordered: Vec<(u16, i16, i16)> = Vec::with_capacity(glyphs.len());
        for &(c, w, h) in glyphs {
            let code = c as u16;
            if seen_codes.insert(code) {
                ordered.push((code, w, h));
            }
        }
        let num_glyphs = (ordered.len() + 1) as u16;
        let head_extent = override_boxes.unwrap_or_else(|| {
            ordered
                .iter()
                .map(|&(_, w, h)| w.max(h))
                .max()
                .unwrap_or(700)
        });

        let mut glyf = Vec::new();
        let mut loca = Vec::new();
        put_u32(&mut loca, 0);
        put_u32(&mut loca, 0);
        for &(_, w, h) in &ordered {
            let g = build_rect_glyph(w, h, override_boxes.unwrap_or_else(|| w.max(h)));
            glyf.extend_from_slice(&g);
            put_u32(&mut loca, glyf.len() as u32);
        }

        let mut cmap_entries: Vec<(u16, u16)> = ordered
            .iter()
            .enumerate()
            .map(|(idx, &(code, _, _))| (code, (idx + 1) as u16))
            .collect();
        cmap_entries.sort_by_key(|&(code, _)| code);

        let seg_count = (cmap_entries.len() + 1) as u16;
        let seg_count_x2 = seg_count * 2;
        let search_range = 2 * (1u16 << (15 - seg_count.leading_zeros()));
        let entry_selector = (search_range / 2).trailing_zeros() as u16;
        let range_shift = seg_count_x2.saturating_sub(search_range);
        let mut subtable = Vec::new();
        put_u16(&mut subtable, 4);
        let subtable_len = 16 + 8 * seg_count;
        put_u16(&mut subtable, subtable_len);
        put_u16(&mut subtable, 0);
        put_u16(&mut subtable, seg_count_x2);
        put_u16(&mut subtable, search_range);
        put_u16(&mut subtable, entry_selector);
        put_u16(&mut subtable, range_shift);
        for &(code, _) in &cmap_entries {
            put_u16(&mut subtable, code);
        }
        put_u16(&mut subtable, 0xFFFF);
        put_u16(&mut subtable, 0);
        for &(code, _) in &cmap_entries {
            put_u16(&mut subtable, code);
        }
        put_u16(&mut subtable, 0xFFFF);
        for &(code, gid) in &cmap_entries {
            let delta = gid.wrapping_sub(code) as i16;
            put_i16(&mut subtable, delta);
        }
        put_i16(&mut subtable, 1);
        for _ in 0..seg_count {
            put_u16(&mut subtable, 0);
        }

        let mut cmap = Vec::new();
        put_u16(&mut cmap, 0);
        put_u16(&mut cmap, 1);
        put_u16(&mut cmap, 3);
        put_u16(&mut cmap, 1);
        put_u32(&mut cmap, 12);
        cmap.extend_from_slice(&subtable);

        let mut head = Vec::with_capacity(54);
        put_u32(&mut head, 0x0001_0000);
        put_u32(&mut head, 0x0001_0000);
        put_u32(&mut head, 0);
        put_u32(&mut head, 0x5F0F_3CF5);
        put_u16(&mut head, 0x000B);
        put_u16(&mut head, 1000);
        head.extend_from_slice(&[0u8; 16]);
        put_i16(&mut head, 0);
        put_i16(&mut head, descent);
        put_i16(&mut head, 50i16.saturating_add(head_extent));
        put_i16(&mut head, head_extent.max(ascent));
        put_u16(&mut head, 0);
        put_u16(&mut head, 8);
        put_i16(&mut head, 2);
        put_i16(&mut head, 1);
        put_i16(&mut head, 0);

        let mut hhea = Vec::with_capacity(36);
        put_u32(&mut hhea, 0x0001_0000);
        put_i16(&mut hhea, ascent);
        put_i16(&mut hhea, descent);
        put_i16(&mut hhea, 0);
        put_u16(&mut hhea, 1000);
        put_i16(&mut hhea, 0);
        put_i16(&mut hhea, 0);
        put_i16(&mut hhea, 50i16.saturating_add(head_extent));
        put_i16(&mut hhea, 1);
        put_i16(&mut hhea, 0);
        put_i16(&mut hhea, 0);
        hhea.extend_from_slice(&[0u8; 8]);
        put_i16(&mut hhea, 0);
        put_u16(&mut hhea, num_glyphs);

        let mut hmtx = Vec::with_capacity(num_glyphs as usize * 4);
        for _ in 0..num_glyphs {
            put_u16(&mut hmtx, 1000);
            put_i16(&mut hmtx, 50);
        }

        let mut maxp = Vec::with_capacity(32);
        put_u32(&mut maxp, 0x0001_0000);
        put_u16(&mut maxp, num_glyphs);
        put_u16(&mut maxp, 4);
        put_u16(&mut maxp, 1);
        maxp.extend_from_slice(&[0u8; 22]);

        let mut post = Vec::with_capacity(32);
        put_u32(&mut post, 0x0003_0000);
        post.extend_from_slice(&[0u8; 28]);

        let mut tables: Vec<([u8; 4], Vec<u8>)> = vec![
            (*b"cmap", cmap),
            (*b"glyf", glyf),
            (*b"head", head),
            (*b"hhea", hhea),
            (*b"hmtx", hmtx),
            (*b"loca", loca),
            (*b"maxp", maxp),
            (*b"post", post),
        ];
        tables.sort_by_key(|(tag, _)| *tag);

        let num_tables = tables.len() as u16;
        let search_range = 16 * (1u16 << (15 - num_tables.leading_zeros()));
        let entry_selector = (search_range / 16).trailing_zeros() as u16;
        let range_shift = num_tables * 16 - search_range;

        let mut out = Vec::new();
        put_u32(&mut out, 0x0001_0000);
        put_u16(&mut out, num_tables);
        put_u16(&mut out, search_range);
        put_u16(&mut out, entry_selector);
        put_u16(&mut out, range_shift);

        let mut offset = 12 + (tables.len() * 16) as u32;
        for (tag, data) in &tables {
            out.extend_from_slice(tag);
            put_u32(&mut out, 0);
            put_u32(&mut out, offset);
            put_u32(&mut out, data.len() as u32);
            let padded = (data.len() + 3) & !3;
            offset += padded as u32;
        }
        for (_, data) in &tables {
            out.extend_from_slice(data);
            while out.len() % 4 != 0 {
                out.push(0);
            }
        }
        out
    }

    fn build_minimal_ttf_with_extents(
        glyphs: &[(char, i16)],
        override_boxes: Option<i16>,
    ) -> Vec<u8> {
        let rects: Vec<(char, i16, i16)> = glyphs.iter().map(|&(c, e)| (c, e, e)).collect();
        build_minimal_ttf_with_metrics(&rects, 800, -200, override_boxes)
    }

    fn build_minimal_ttf(chars: &[char], glyph_extent: i16) -> Vec<u8> {
        let pairs: Vec<(char, i16)> = chars.iter().map(|&c| (c, glyph_extent)).collect();
        build_minimal_ttf_with_extents(&pairs, None)
    }

    fn build_ttc(fonts: &[&[u8]]) -> Vec<u8> {
        let header_len = 12 + fonts.len() * 4;
        let mut offsets = Vec::with_capacity(fonts.len());
        let mut cursor = header_len;
        for font in fonts {
            offsets.push(cursor as u32);
            cursor += (font.len() + 3) & !3;
        }

        let mut out = Vec::with_capacity(cursor);
        out.extend_from_slice(b"ttcf");
        put_u32(&mut out, 0x0001_0000);
        put_u32(&mut out, fonts.len() as u32);
        for &off in &offsets {
            put_u32(&mut out, off);
        }

        for (&base, font) in offsets.iter().zip(fonts.iter()) {
            let mut relocated = font.to_vec();
            let num_tables = u16::from_be_bytes([relocated[4], relocated[5]]) as usize;
            for i in 0..num_tables {
                let off_pos = 12 + i * 16 + 8;
                let rel = u32::from_be_bytes([
                    relocated[off_pos],
                    relocated[off_pos + 1],
                    relocated[off_pos + 2],
                    relocated[off_pos + 3],
                ]);
                let abs = rel + base;
                relocated[off_pos..off_pos + 4].copy_from_slice(&abs.to_be_bytes());
            }
            out.extend_from_slice(&relocated);
            while out.len() % 4 != 0 {
                out.push(0);
            }
        }
        out
    }

    #[test]
    fn preferred_fontconfig_pattern_respects_locale() {
        assert_eq!(
            PreferredCjkLocale::from_locale(None).fontconfig_pattern(),
            "sans-serif:lang=zh-cn"
        );
        assert_eq!(
            PreferredCjkLocale::from_locale(Some("zh_CN.UTF-8")).fontconfig_pattern(),
            "sans-serif:lang=zh-cn"
        );
        assert_eq!(
            PreferredCjkLocale::from_locale(Some("zh_TW.UTF-8")).fontconfig_pattern(),
            "sans-serif:lang=zh-tw"
        );
        assert_eq!(
            PreferredCjkLocale::from_locale(Some("zh_HK.UTF-8")).fontconfig_pattern(),
            "sans-serif:lang=zh-hk"
        );
        assert_eq!(
            PreferredCjkLocale::from_locale(Some("ja_JP.UTF-8")).fontconfig_pattern(),
            "sans-serif:lang=ja"
        );
        assert_eq!(
            PreferredCjkLocale::from_locale(Some("ko_KR.UTF-8")).fontconfig_pattern(),
            "sans-serif:lang=ko"
        );
        assert_eq!(
            PreferredCjkLocale::from_locale(Some("en_US.UTF-8")).fontconfig_pattern(),
            "sans-serif:lang=zh-cn"
        );
        assert_eq!(
            PreferredCjkLocale::from_locale(Some("C")).fontconfig_pattern(),
            "sans-serif:lang=zh-cn"
        );
    }

    #[cfg(all(unix, not(target_os = "macos")))]
    #[test]
    fn parse_fc_match_output_handles_tabs_indexes_crlf_and_invalid_lines() {
        let sample = b"/usr/share/fonts/TTF/msyh.ttc\t0\n\
/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc\t2\r\n\
/usr/share/fonts/my fonts/\xe4\xb8\xad\xe6\x96\x87.otf\t3\n\
relative/path/font.ttf\t0\n\
/usr/share/fonts/no-tab.ttf\n\
\n\
/usr/share/fonts/bad-index.ttf\tnotanumber\n";
        let parsed = parse_fc_match_output_bytes(sample);
        assert_eq!(
            parsed,
            vec![
                FontCandidate::with_index("/usr/share/fonts/TTF/msyh.ttc", 0),
                FontCandidate::with_index("/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc", 2),
                FontCandidate::with_index("/usr/share/fonts/my fonts/中文.otf", 3),
                FontCandidate::with_index("/usr/share/fonts/bad-index.ttf", 0),
            ]
        );
    }

    #[cfg(all(unix, not(target_os = "macos")))]
    #[test]
    fn slow_helper_command_is_terminated_within_timeout() {
        let started = Instant::now();
        let output = run_command_stdout_with_timeout(
            "/bin/sh",
            &["-c", "exec sleep 10"],
            Duration::from_millis(80),
        )
        .expect("spawn /bin/sh");
        assert!(output.is_none(), "timed-out helper must return None");
        assert!(
            started.elapsed() < Duration::from_secs(1),
            "helper timeout took too long: {:?}",
            started.elapsed()
        );
    }

    #[cfg(all(unix, not(target_os = "macos")))]
    #[test]
    fn helper_exit_zero_with_descendant_holding_stdout_returns_immediately() {
        let started = Instant::now();
        let output = run_command_stdout_with_timeout(
            "/bin/sh",
            &[
                "-c",
                "(sleep 0.6) & printf '/usr/share/fonts/a.ttf\\t0\\n'; exit 0",
            ],
            Duration::from_millis(200),
        )
        .expect("spawn /bin/sh");
        let bytes = output.expect("stdout captured into unlinked file must succeed promptly");
        assert_eq!(
            parse_fc_match_output_bytes(&bytes),
            vec![FontCandidate::with_index("/usr/share/fonts/a.ttf", 0)]
        );
        assert!(
            started.elapsed() < Duration::from_millis(200),
            "unlinked-file capture must not wait for descendant sleep: {:?}",
            started.elapsed()
        );
    }

    #[test]
    fn stalled_primary_worker_preserves_validated_faces_and_merges_static_fallback() {
        let dir = tempfile::tempdir().expect("tempdir");
        let fc_sc_path = dir.path().join("fc-only-sc.ttf");
        let static_tc_path = dir.path().join("static-tc.ttf");
        fs::write(
            &fc_sc_path,
            build_minimal_ttf(&['A', 'a', '0', '中', '文', '图', '标'], 700),
        )
        .expect("write sc");
        fs::write(
            &static_tc_path,
            build_minimal_ttf(&['A', 'a', '0', '中', '文', '圖', '標'], 700),
        )
        .expect("write tc");

        // Case 1: Primary validates a Fontconfig-only SC face then stalls while
        // static fallback finds nothing; the validated primary face must survive.
        let started = Instant::now();
        let fc_sc_clone = fc_sc_path.clone();
        let loaded_primary_only = run_discovery_with_static_fallback(
            PreferredCjkLocale::ZhCn,
            Duration::from_millis(220),
            Duration::from_millis(120),
            move |deadline, snapshot| {
                let mut selector =
                    FontSelector::with_snapshot(PreferredCjkLocale::ZhCn, Some(snapshot));
                selector.consider_candidates(
                    &[FontCandidate::with_index(&fc_sc_clone, 0)],
                    deadline,
                    0,
                );
                // Stall on a slow secondary candidate past the entire budget.
                thread::sleep(Duration::from_millis(800));
                PrimaryDiscoveryResult {
                    selection: selector.finish_snapshot(),
                    has_primary_han: true,
                    static_completed: false,
                }
            },
            |_deadline, _snapshot| SelectorSnapshot::default(),
        );
        assert_eq!(
            loaded_primary_only.len(),
            1,
            "validated Fontconfig face must not be discarded when secondary work stalls"
        );
        assert!(
            started.elapsed() < Duration::from_millis(450),
            "total discovery budget was exceeded: {:?}",
            started.elapsed()
        );

        // Case 2: Under ZhTw, primary validates SC then stalls while static finds
        // TC; coordinator merges both with TC at index 0 and SC at index 1.
        let fc_sc_clone = fc_sc_path.clone();
        let static_tc_clone = static_tc_path.clone();
        let merged = run_discovery_with_static_fallback(
            PreferredCjkLocale::ZhTw,
            Duration::from_millis(220),
            Duration::from_millis(120),
            move |deadline, snapshot| {
                let mut selector =
                    FontSelector::with_snapshot(PreferredCjkLocale::ZhTw, Some(snapshot));
                selector.consider_candidates(
                    &[FontCandidate::with_index(&fc_sc_clone, 0)],
                    deadline,
                    0,
                );
                thread::sleep(Duration::from_millis(800));
                PrimaryDiscoveryResult {
                    selection: selector.finish_snapshot(),
                    has_primary_han: false,
                    static_completed: false,
                }
            },
            move |deadline, snapshot| {
                let mut selector =
                    FontSelector::with_snapshot(PreferredCjkLocale::ZhTw, Some(snapshot));
                selector.consider_candidates(
                    &[FontCandidate::with_index(&static_tc_clone, 0)],
                    deadline,
                    0,
                );
                selector.finish_snapshot()
            },
        );
        assert_eq!(merged.len(), 2, "must combine primary SC and static TC");
        let first = FontRef::try_from_slice_and_index(&merged[0].bytes, merged[0].face_index)
            .expect("parse merged primary");
        let second = FontRef::try_from_slice_and_index(&merged[1].bytes, merged[1].face_index)
            .expect("parse merged secondary");
        assert_eq!(probe_glyph(&first, '圖'), GlyphProbe::Valid);
        assert_eq!(probe_glyph(&second, '图'), GlyphProbe::Valid);
    }

    #[test]
    fn stalled_static_worker_preserves_validated_sc_and_general_han_faces() {
        let dir = tempfile::tempdir().expect("tempdir");
        let locale = PreferredCjkLocale::ZhCn;
        let total_budget = Duration::from_millis(500);
        let static_reserve = Duration::from_millis(350);
        for (name, glyphs, stall_primary) in [
            ("static-sc", &['中', '文', '图', '标'][..], false),
            ("static-general-han", &['中', '文', '一'][..], true),
        ] {
            let path = dir.path().join(format!("{name}.ttf"));
            let bytes = build_minimal_ttf(glyphs, 700);
            fs::write(&path, &bytes).expect("write static face");
            let (release_primary, wait_primary) = mpsc::channel::<()>();
            let (release_static, wait_static) = mpsc::channel::<()>();
            let started = Instant::now();
            let loaded = run_discovery_with_static_fallback(
                locale,
                total_budget,
                static_reserve,
                move |_, _| {
                    if stall_primary {
                        let _ = wait_primary.recv();
                    }
                    PrimaryDiscoveryResult {
                        selection: SelectorSnapshot::default(),
                        has_primary_han: false,
                        static_completed: false,
                    }
                },
                move |deadline, snapshot| {
                    let mut selector = FontSelector::with_snapshot(locale, Some(snapshot));
                    selector.consider_candidates(
                        &[FontCandidate::with_index(path, 0)],
                        deadline,
                        0,
                    );
                    // Simulate a later blocking open: the coordinator must return
                    // before this worker can send its final snapshot.
                    let _ = wait_static.recv();
                    selector.finish_snapshot()
                },
            );
            let elapsed = started.elapsed();
            drop((release_primary, release_static));
            assert_eq!(loaded.len(), 1, "validated {name} must survive the stall");
            assert_eq!(&*loaded[0].bytes, bytes);
            assert_eq!(loaded[0].face_index, 0);
            assert!(
                elapsed < total_budget + Duration::from_millis(250),
                "{name}: discovery exceeded its budget: {elapsed:?}"
            );
        }
    }

    #[test]
    fn validation_timeout_mid_load_does_not_poison_seen_and_allows_retry() {
        let dir = tempfile::tempdir().expect("tempdir");
        let sc_path = dir.path().join("shared-candidate.ttf");
        fs::write(
            &sc_path,
            build_minimal_ttf(&['A', 'a', '0', '中', '文', '图', '标'], 700),
        )
        .expect("write sc");

        let mut selector = FontSelector::new(PreferredCjkLocale::ZhCn);
        let candidate = FontCandidate::with_index(&sc_path, 0);
        let future = Instant::now() + Duration::from_secs(2);
        let expired = Instant::now();

        // Read succeeds (`future` read_deadline), but outline validation stops at
        // `expired` validation_deadline. `reads_remaining` drops by 1 (proving the
        // file was actually read), yet `seen` must remain empty so a retry succeeds.
        selector.consider_candidates_with_deadlines(&[candidate.clone()], future, expired, 0);
        assert!(selector.loaded.is_empty());
        assert_eq!(
            selector.reads_remaining,
            MAX_CANDIDATE_FILE_READS - 1,
            "first pass must have reached fs::read and outline validation"
        );
        assert!(
            selector.seen.is_empty(),
            "validation timeout must not poison seen set"
        );

        // Retry with a valid deadline must load the exact same path and face.
        selector.consider_candidates(&[candidate], future, 0);
        assert_eq!(selector.finish().len(), 1);
    }

    #[test]
    fn invalid_corrupt_and_oversized_outline_fonts_are_rejected_safely() {
        let dir = tempfile::tempdir().expect("tempdir");
        let empty = dir.path().join("empty.ttf");
        fs::write(&empty, b"").expect("write empty");
        let corrupt = dir.path().join("corrupt.ttf");
        fs::write(&corrupt, b"not a valid font file at all").expect("write corrupt");
        let oversized = dir.path().join("oversized.ttf");
        fs::write(
            &oversized,
            build_minimal_ttf(&SIMPLIFIED_HAN_PROBES, 15_000),
        )
        .expect("write oversized");
        let mixed_bad = dir.path().join("mixed-oversized-han.ttf");
        fs::write(
            &mixed_bad,
            build_minimal_ttf_with_extents(&[('あ', 700), ('ア', 700), ('中', 15_000)], None),
        )
        .expect("write mixed bad");
        // Valid probes + one oversized NON-probe glyph ('龍') with BOTH head bbox
        // AND glyf header bbox falsified to 700 units: parser-computed outline
        // bounds validation must still reject it.
        let oversized_non_probe = dir.path().join("oversized-non-probe.ttf");
        fs::write(
            &oversized_non_probe,
            build_minimal_ttf_with_extents(
                &[
                    ('A', 700),
                    ('a', 700),
                    ('0', 700),
                    ('中', 700),
                    ('文', 700),
                    ('图', 700),
                    ('标', 700),
                    ('龍', 15_000),
                ],
                Some(700),
            ),
        )
        .expect("write oversized non-probe");
        let missing = dir.path().join("missing.ttc");

        let mut selector = FontSelector::new(PreferredCjkLocale::ZhCn);
        selector.consider_candidates(
            &[
                FontCandidate::with_index(&missing, 0),
                FontCandidate::with_index(&empty, 0),
                FontCandidate::with_index(&corrupt, 0),
                FontCandidate::with_index(&oversized, 0),
                FontCandidate::with_index(&mixed_bad, 0),
                FontCandidate::with_index(&oversized_non_probe, 0),
                FontCandidate::with_index(dir.path(), 0),
            ],
            Instant::now() + Duration::from_secs(2),
            0,
        );
        assert!(selector.finish().is_empty());
    }

    #[test]
    fn render_time_sanitizer_replaces_unsampled_oversized_glyph_in_large_font_without_epaint_panic()
    {
        // Build a large >1024-glyph font with valid probes and ONE unsampled
        // oversized glyph (30,000 units = 600px at 20px scale, exceeding a
        // 512px max_texture_side atlas) with both head & glyf boxes falsified.
        let mut glyphs: Vec<(char, i16)> = vec![
            ('A', 700),
            ('a', 700),
            ('0', 700),
            ('中', 700),
            ('文', 700),
            ('图', 700),
            ('标', 700),
        ];
        // Populate 1,090 additional BMP CJK Unified Ideographs so glyph_count > 1024.
        // Pick an exact glyph index skipped by the 1024-sample stride so startup
        // sampling accepts the face and the render-time guard is directly tested.
        for code in 0x4E00u32..(0x4E00u32 + 1090) {
            let ch = char::from_u32(code).expect("valid char");
            if matches!(ch, '中' | '文' | '图' | '标') {
                continue;
            }
            glyphs.push((ch, 700));
        }
        glyphs.sort_by_key(|&(c, _)| c as u16);
        let glyph_count = glyphs.len() + 1;
        let sampled: HashSet<usize> = (0..MAX_OUTLINE_VALIDATION_GLYPHS)
            .map(|s| (s * glyph_count) / MAX_OUTLINE_VALIDATION_GLYPHS)
            .collect();
        let unsampled_idx = (0..glyphs.len())
            .find(|&idx| {
                let gid = idx + 1;
                !sampled.contains(&gid)
                    && !matches!(glyphs[idx].0, 'A' | 'a' | '0' | '中' | '文' | '图' | '标')
            })
            .expect("must have at least one unsampled non-probe glyph");
        let oversized_char = glyphs[unsampled_idx].0;
        glyphs[unsampled_idx].1 = 30_000;
        let bytes: Arc<[u8]> = Arc::from(build_minimal_ttf_with_extents(&glyphs, Some(700)));
        // Confirm the large font passes bounded startup sampling (the oversized
        // glyph sits on an unsampled glyph ID) so the render-time guard is the
        // layer preventing epaint's atlas assertion.
        let selected = select_face_from_bytes(&bytes, 0, Instant::now() + Duration::from_secs(2));
        let FaceSelection::Selected(loaded_font, _) = selected else {
            panic!("large font with unsampled oversized glyph should pass startup sampling");
        };
        let loaded = vec![loaded_font];

        let raw_text = format!("中文{oversized_char}图标");
        // At 40px render scale (e.g. 20pt @ 2x HiDPI), 30,000 units = 1,200px,
        // exceeding a 1,024px texture atlas width.
        let sanitized =
            sanitize_text_against_fonts(&loaded, u8::MAX, &raw_text, 40.0, 1.0, 1024, None);
        assert_eq!(
            sanitized.as_ref(),
            "中文\u{FFFD}图标",
            "only the atlas-exceeding glyph must be substituted at render scale"
        );

        // Render the sanitized string in egui with max_texture_side = 1024 to
        // verify zero atlas panic while the valid Han glyphs render normally.
        let mut fonts = egui::FontDefinitions::default();
        fonts.font_data.insert(
            "tagger-cjk".into(),
            egui::FontData::from_owned(bytes.to_vec()).into(),
        );
        insert_loaded_font_names(&mut fonts, &["tagger-cjk".into()], true);

        let context = egui::Context::default();
        context.set_fonts(fonts);
        let mut input = egui::RawInput::default();
        input.max_texture_side = Some(1024);
        input.screen_rect = Some(egui::Rect::from_min_size(
            egui::pos2(0.0, 0.0),
            egui::vec2(400.0, 200.0),
        ));
        let sanitized_owned = sanitized.into_owned();
        let mut rendered_chars = Vec::new();
        let _ = context.run(input, |ctx| {
            ctx.fonts(|f| {
                let galley = f.layout_no_wrap(
                    sanitized_owned.clone(),
                    egui::FontId::proportional(40.0),
                    egui::Color32::WHITE,
                );
                rendered_chars = galley.rows[0].glyphs.iter().map(|g| g.chr).collect();
            });
        });
        assert_eq!(rendered_chars, vec!['中', '文', '\u{FFFD}', '图', '标']);
    }

    #[test]
    fn window_title_job_replaces_unsampled_oversized_line_feed_before_layout() {
        let mut glyphs = vec![
            ('A', 700, 700),
            ('a', 700, 700),
            ('0', 700, 700),
            ('中', 700, 700),
            ('文', 700, 700),
            ('图', 700, 700),
            ('标', 700, 700),
        ];
        glyphs
            .extend((0x5000..0x5000 + 1090).map(|code| (char::from_u32(code).unwrap(), 700, 700)));
        // Include the new LF glyph and .notdef in the startup sampler's glyph count.
        let glyph_count = glyphs.len() + 2;
        let sampled: HashSet<usize> = (0..MAX_OUTLINE_VALIDATION_GLYPHS)
            .map(|sample| sample * glyph_count / MAX_OUTLINE_VALIDATION_GLYPHS)
            .collect();
        let lf_gid = (1..glyph_count).find(|gid| !sampled.contains(gid)).unwrap();
        glyphs.insert(lf_gid - 1, ('\n', 30_000, 700));
        let bytes: Arc<[u8]> = Arc::from(build_minimal_ttf_with_metrics(
            &glyphs,
            800,
            -200,
            Some(700),
        ));
        let FaceSelection::Selected(font, _) =
            select_face_from_bytes(&bytes, 0, Instant::now() + Duration::from_secs(2))
        else {
            panic!("large font with unsampled LF must pass startup validation");
        };
        let parsed = FontRef::try_from_slice(&bytes).unwrap();
        assert_eq!(parsed.glyph_id('\n'), GlyphId(lf_gid as u16));
        assert!(!glyph_fits_atlas_at_render_scale(
            &parsed,
            parsed.glyph_id('\n'),
            13.0,
            3.0,
            1024
        ));

        let ctx = egui::Context::default();
        let mut fonts = egui::FontDefinitions::default();
        apply_system_fonts_with_mask(&mut fonts, &[font], 1, |_, font| {
            egui::FontData::from_owned(font.bytes.to_vec())
        });
        ctx.set_fonts(fonts);
        let mut input = egui::RawInput {
            max_texture_side: Some(1024),
            ..Default::default()
        };
        input
            .viewports
            .get_mut(&egui::ViewportId::ROOT)
            .unwrap()
            .native_pixels_per_point = Some(3.0);
        let _ = ctx.run(input, |ctx| {
            egui::CentralPanel::default().show(ctx, |ui| {
                let job = super::super::ui::window_title_job(
                    ui,
                    "中文\n图标",
                    300.0,
                    egui::Color32::WHITE,
                );
                let galley = ui.fonts(|fonts| fonts.layout_job(job));
                assert_eq!(galley.rows.len(), 1);
                assert_eq!(galley.job.text, "中文 图标");
            });
        });
    }

    #[test]
    fn render_time_sanitizer_matches_epaint_per_face_height_scaling() {
        // Build a >1024-glyph font with height_unscaled / units_per_em = 1.2
        // (ascent=1000, descent=-200, units_per_em=1000).
        // `ab_glyph::with_scale(s)` multiplies coordinates by `s / height_unscaled`.
        // Put an unsampled glyph of width 27_000 units (height 700 units):
        // - Naive scale = round(40.0 * 1.0) = 40 -> 27_000 * 40 / 1200 = 900px <= 1024 (WRONG)
        // - epaint scale = round(40.0 * 1.0 * 1.2) = 48 -> 27_000 * 48 / 1200 = 1080px > 1024 (PANIC)
        let mut glyphs: Vec<(char, i16, i16)> = vec![
            ('A', 700, 700),
            ('a', 700, 700),
            ('0', 700, 700),
            ('中', 700, 700),
            ('文', 700, 700),
            ('图', 700, 700),
            ('标', 700, 700),
        ];
        for code in 0x4E00u32..(0x4E00u32 + 1090) {
            let ch = char::from_u32(code).expect("valid char");
            if matches!(ch, '中' | '文' | '图' | '标') {
                continue;
            }
            glyphs.push((ch, 700, 700));
        }
        glyphs.sort_by_key(|&(c, _, _)| c as u16);
        let glyph_count = glyphs.len() + 1;
        let sampled: HashSet<usize> = (0..MAX_OUTLINE_VALIDATION_GLYPHS)
            .map(|s| (s * glyph_count) / MAX_OUTLINE_VALIDATION_GLYPHS)
            .collect();
        let unsampled_idx = (0..glyphs.len())
            .find(|&idx| {
                let gid = idx + 1;
                !sampled.contains(&gid)
                    && !matches!(glyphs[idx].0, 'A' | 'a' | '0' | '中' | '文' | '图' | '标')
            })
            .expect("unsampled glyph");
        let wide_char = glyphs[unsampled_idx].0;
        glyphs[unsampled_idx].1 = 27_000;
        glyphs[unsampled_idx].2 = 700;

        let bytes: Arc<[u8]> = Arc::from(build_minimal_ttf_with_metrics(
            &glyphs,
            1000,
            -200,
            Some(700),
        ));
        let parsed = FontRef::try_from_slice_and_index(&bytes, 0).expect("parse font");
        let gid = parsed.glyph_id(wide_char);
        let naive_w = parsed
            .outline_glyph(gid.with_scale(40.0))
            .expect("naive outline")
            .px_bounds()
            .width() as usize;
        let epaint_s = epaint_scale_in_pixels(&parsed, 40.0, 1.0).expect("epaint scale");
        let epaint_w = parsed
            .outline_glyph(gid.with_scale(epaint_s as f32))
            .expect("epaint outline")
            .px_bounds()
            .width() as usize;
        assert!(
            naive_w <= 1024 && epaint_w > 1024,
            "fixture must sit strictly between naive ({naive_w}) and epaint ({epaint_w}) width"
        );
        let FaceSelection::Selected(loaded_font, _) =
            select_face_from_bytes(&bytes, 0, Instant::now() + Duration::from_secs(2))
        else {
            panic!("font with unsampled wide glyph should pass startup sampling");
        };

        let raw = format!("中{wide_char}文");
        let sanitized =
            sanitize_text_against_fonts(&[loaded_font], u8::MAX, &raw, 40.0, 1.0, 1024, None);
        assert_eq!(
            sanitized.as_ref(),
            "中\u{FFFD}文",
            "per-face height_unscaled/units_per_em scaling (1.2x -> 1080px > 1024px) must reject glyph"
        );

        let mut fonts = egui::FontDefinitions::default();
        fonts.font_data.insert(
            "tagger-cjk".into(),
            egui::FontData::from_owned(bytes.to_vec()).into(),
        );
        insert_loaded_font_names(&mut fonts, &["tagger-cjk".into()], true);
        let context = egui::Context::default();
        context.set_fonts(fonts);
        let mut input = egui::RawInput::default();
        input.max_texture_side = Some(1024);
        input.screen_rect = Some(egui::Rect::from_min_size(
            egui::pos2(0.0, 0.0),
            egui::vec2(400.0, 200.0),
        ));
        let sanitized_owned = sanitized.into_owned();
        let _ = context.run(input, |ctx| {
            ctx.fonts(|f| {
                let _ = f.layout_no_wrap(
                    sanitized_owned.clone(),
                    egui::FontId::proportional(40.0),
                    egui::Color32::WHITE,
                );
            });
        });
    }

    #[test]
    fn render_time_sanitizer_blocks_tall_glyph_that_would_overflow_epaint_atlas() {
        // Build a >1024-glyph font with a narrow-but-tall unsampled glyph:
        // width = 1_000 units (40px <= 1024), height = 22_500 units (900px <= 1024).
        // Once the atlas has advanced to a later row, a 900px-tall glyph enters
        // epaint's overflow path (resetting cursor.1 = image.height() / 3 without
        // resizing) and panics out of bounds unless height <= atlas_limit / 3.
        let mut glyphs: Vec<(char, i16, i16)> = vec![
            ('A', 700, 700),
            ('a', 700, 700),
            ('0', 700, 700),
            ('中', 700, 700),
            ('文', 700, 700),
            ('图', 700, 700),
            ('标', 700, 700),
        ];
        for code in 0x4E00u32..(0x4E00u32 + 1090) {
            let ch = char::from_u32(code).expect("valid char");
            if matches!(ch, '中' | '文' | '图' | '标') {
                continue;
            }
            glyphs.push((ch, 700, 700));
        }
        glyphs.sort_by_key(|&(c, _, _)| c as u16);
        let glyph_count = glyphs.len() + 1;
        let sampled: HashSet<usize> = (0..MAX_OUTLINE_VALIDATION_GLYPHS)
            .map(|s| (s * glyph_count) / MAX_OUTLINE_VALIDATION_GLYPHS)
            .collect();
        let unsampled_idx = (0..glyphs.len())
            .find(|&idx| {
                let gid = idx + 1;
                !sampled.contains(&gid)
                    && !matches!(glyphs[idx].0, 'A' | 'a' | '0' | '中' | '文' | '图' | '标')
            })
            .expect("unsampled glyph");
        let tall_char = glyphs[unsampled_idx].0;
        glyphs[unsampled_idx].1 = 1_000;
        glyphs[unsampled_idx].2 = 22_500;

        let bytes: Arc<[u8]> = Arc::from(build_minimal_ttf_with_metrics(
            &glyphs,
            800,
            -200,
            Some(700),
        ));
        let FaceSelection::Selected(loaded_font, _) =
            select_face_from_bytes(&bytes, 0, Instant::now() + Duration::from_secs(2))
        else {
            panic!("font with unsampled tall glyph should pass startup sampling");
        };

        let raw = format!("中{tall_char}文");
        let sanitized =
            sanitize_text_against_fonts(&[loaded_font], u8::MAX, &raw, 40.0, 1.0, 1024, None);
        assert_eq!(
            sanitized.as_ref(),
            "中\u{FFFD}文",
            "glyph taller than atlas_limit/3 must be rejected to prevent epaint overflow panic"
        );

        let mut fonts = egui::FontDefinitions::default();
        fonts.font_data.insert(
            "tagger-cjk".into(),
            egui::FontData::from_owned(bytes.to_vec()).into(),
        );
        insert_loaded_font_names(&mut fonts, &["tagger-cjk".into()], true);
        let context = egui::Context::default();
        context.set_fonts(fonts);
        let mut input = egui::RawInput::default();
        input.max_texture_side = Some(1024);
        input.screen_rect = Some(egui::Rect::from_min_size(
            egui::pos2(0.0, 0.0),
            egui::vec2(400.0, 200.0),
        ));
        // Advance the atlas onto multiple rows with normal Han glyphs first,
        // then render the sanitized string containing the replaced tall glyph.
        let warmup: String = glyphs
            .iter()
            .filter(|&&(c, _, _)| c != tall_char)
            .take(80)
            .map(|&(c, _, _)| c)
            .collect();
        let sanitized_owned = sanitized.into_owned();
        let _ = context.run(input, |ctx| {
            ctx.fonts(|f| {
                let _ = f.layout_no_wrap(
                    warmup.clone(),
                    egui::FontId::proportional(40.0),
                    egui::Color32::WHITE,
                );
                let _ = f.layout_no_wrap(
                    sanitized_owned.clone(),
                    egui::FontId::proportional(40.0),
                    egui::Color32::WHITE,
                );
            });
        });
    }

    #[test]
    fn startup_validation_rejects_oversized_implicit_egui_glyphs_in_large_font() {
        for bad_implicit in ['◻', '…', '°', '•', '?'] {
            let mut glyphs: Vec<(char, i16, i16)> = vec![
                ('A', 700, 700),
                ('a', 700, 700),
                ('0', 700, 700),
                ('中', 700, 700),
                ('文', 700, 700),
                ('图', 700, 700),
                ('标', 700, 700),
            ];
            for code in 0x4E00u32..(0x4E00u32 + 1090) {
                let ch = char::from_u32(code).expect("valid char");
                if matches!(ch, '中' | '文' | '图' | '标') || ch == bad_implicit {
                    continue;
                }
                glyphs.push((ch, 700, 700));
            }
            // Place `bad_implicit` at a strictly unsampled glyph ID so startup
            // stride sampling misses it and only `validate_implicit_egui_glyphs`
            // can reject the face.
            let glyph_count = glyphs.len() + 2; // +1 for .notdef, +1 for bad_implicit
            let sampled: HashSet<usize> = (0..MAX_OUTLINE_VALIDATION_GLYPHS)
                .map(|s| (s * glyph_count) / MAX_OUTLINE_VALIDATION_GLYPHS)
                .collect();
            let unsampled_gid = (1..glyph_count)
                .find(|gid| !sampled.contains(gid))
                .expect("must have at least one unsampled glyph ID");
            glyphs.insert(unsampled_gid - 1, (bad_implicit, 25_000, 25_000));

            let bytes: Arc<[u8]> = Arc::from(build_minimal_ttf_with_metrics(
                &glyphs,
                800,
                -200,
                Some(700),
            ));
            let parsed = FontRef::try_from_slice_and_index(&bytes, 0).expect("parse font");
            let bad_gid = parsed.glyph_id(bad_implicit).0 as usize;
            assert!(
                !sampled.contains(&bad_gid),
                "implicit glyph {bad_implicit:?} (gid {bad_gid}) must be unsampled by stride check"
            );
            assert_eq!(
                validate_parser_computed_outlines(
                    &parsed,
                    1000.0,
                    Instant::now() + Duration::from_secs(2)
                ),
                OutlineValidation::Valid,
                "stride outline validator must miss unsampled implicit glyph {bad_implicit:?}"
            );
            let selected =
                select_face_from_bytes(&bytes, 0, Instant::now() + Duration::from_secs(2));
            assert!(
                matches!(selected, FaceSelection::Rejected),
                "font with unsampled oversized implicit egui glyph {bad_implicit:?} must be rejected at startup"
            );
        }
    }

    #[test]
    fn render_time_sanitizer_validates_ideographic_space_u3000_without_blanket_whitespace_exemption(
    ) {
        // U+3000 IDEOGRAPHIC SPACE is whitespace (`char::is_whitespace() == true`),
        // yet epaint looks it up and rasterizes its outline if mapped.
        let mut glyphs: Vec<(char, i16, i16)> = vec![
            ('A', 700, 700),
            ('a', 700, 700),
            ('0', 700, 700),
            ('中', 700, 700),
            ('文', 700, 700),
            ('图', 700, 700),
            ('标', 700, 700),
        ];
        for code in 0x4E00u32..(0x4E00u32 + 1090) {
            let ch = char::from_u32(code).expect("valid char");
            if matches!(ch, '中' | '文' | '图' | '标') {
                continue;
            }
            glyphs.push((ch, 700, 700));
        }
        let glyph_count = glyphs.len() + 2;
        let sampled: HashSet<usize> = (0..MAX_OUTLINE_VALIDATION_GLYPHS)
            .map(|s| (s * glyph_count) / MAX_OUTLINE_VALIDATION_GLYPHS)
            .collect();
        let unsampled_gid = (1..glyph_count)
            .find(|gid| !sampled.contains(gid))
            .expect("unsampled gid");
        glyphs.insert(unsampled_gid - 1, ('\u{3000}', 30_000, 700));

        let bytes: Arc<[u8]> = Arc::from(build_minimal_ttf_with_metrics(
            &glyphs,
            800,
            -200,
            Some(700),
        ));
        let FaceSelection::Selected(loaded_font, _) =
            select_face_from_bytes(&bytes, 0, Instant::now() + Duration::from_secs(2))
        else {
            panic!("font with unsampled oversized U+3000 should pass startup sampling");
        };

        let raw = "中文\u{3000}图标";
        let sanitized =
            sanitize_text_against_fonts(&[loaded_font], u8::MAX, raw, 40.0, 1.0, 1024, None);
        assert_eq!(
            sanitized.as_ref(),
            "中文\u{FFFD}图标",
            "oversized U+3000 must be substituted rather than exempted as whitespace"
        );

        let mut fonts = egui::FontDefinitions::default();
        fonts.font_data.insert(
            "tagger-cjk".into(),
            egui::FontData::from_owned(bytes.to_vec()).into(),
        );
        insert_loaded_font_names(&mut fonts, &["tagger-cjk".into()], true);
        let context = egui::Context::default();
        context.set_fonts(fonts);
        let mut input = egui::RawInput::default();
        input.max_texture_side = Some(1024);
        input.screen_rect = Some(egui::Rect::from_min_size(
            egui::pos2(0.0, 0.0),
            egui::vec2(400.0, 200.0),
        ));
        let sanitized_owned = sanitized.into_owned();
        let _ = context.run(input, |ctx| {
            ctx.fonts(|f| {
                let _ = f.layout_no_wrap(
                    sanitized_owned.clone(),
                    egui::FontId::proportional(40.0),
                    egui::Color32::WHITE,
                );
            });
        });
    }

    #[test]
    fn live_scale_font_guard_drops_unsafe_face_at_high_scale_and_no_upper_clamp_on_explicit_text() {
        // Build a >1024-glyph font where '◻' is 11,900 units wide (11.9 em) and 700
        // units tall, placed on an unsampled glyph ID:
        // - Startup implicit check (20pt * 4x, atlas 1024): 11.9 * 80 = 952px <= 1024 -> PASS
        // - Live frame at 18pt * 40x, atlas 8192: 11.9 * 720 = 8,568px > 8192 -> MUST DROP
        // Also place a normal unsampled Han char '龍' at 6,000 units (6.0 em):
        // - At 14pt * 40x (= 560px), 6.0 * 560 = 3,360px > 2,048px atlas -> MUST SANITIZE
        //   (if pixels_per_point were clamped to 16, 6.0 * 224 = 1,344px <= 2,048px -> BUG!)
        let mut glyphs: Vec<(char, i16, i16)> = vec![
            ('A', 700, 700),
            ('a', 700, 700),
            ('0', 700, 700),
            ('中', 700, 700),
            ('文', 700, 700),
            ('图', 700, 700),
            ('标', 700, 700),
        ];
        for code in 0x4E00u32..(0x4E00u32 + 1090) {
            let ch = char::from_u32(code).expect("valid char");
            if matches!(ch, '中' | '文' | '图' | '标' | '龍') {
                continue;
            }
            glyphs.push((ch, 700, 700));
        }
        let glyph_count = glyphs.len() + 3;
        let sampled: HashSet<usize> = (0..MAX_OUTLINE_VALIDATION_GLYPHS)
            .map(|s| (s * glyph_count) / MAX_OUTLINE_VALIDATION_GLYPHS)
            .collect();
        let unsampled: Vec<usize> = (1..glyph_count)
            .filter(|gid| !sampled.contains(gid))
            .take(2)
            .collect();
        assert_eq!(unsampled.len(), 2);
        glyphs.insert(unsampled[0] - 1, ('◻', 11_900, 700));
        glyphs.insert(unsampled[1] - 1, ('龍', 6_000, 700));

        let bytes: Arc<[u8]> = Arc::from(build_minimal_ttf_with_metrics(
            &glyphs,
            800,
            -200,
            Some(700),
        ));
        let FaceSelection::Selected(loaded_font, _) =
            select_face_from_bytes(&bytes, 0, Instant::now() + Duration::from_secs(2))
        else {
            panic!("11.9-em '◻' passes startup 20pt*4x check (952px <= 1024px)");
        };
        let loaded = vec![loaded_font];

        // Explicit text check must NOT clamp pixels_per_point to 16.0:
        // at 14pt * 40x with 2048px atlas, '龍' (6.0em -> 3360px) must be replaced.
        let sanitized =
            sanitize_text_against_fonts(&loaded, u8::MAX, "中龍文", 14.0, 40.0, 2048, None);
        assert_eq!(
            sanitized.as_ref(),
            "中\u{FFFD}文",
            "explicit text validation must use live pixels_per_point without clamping at 16x"
        );

        // Live frame guard must drop the face BEFORE context.run at 40x / 8192 atlas
        // so epaint never rasterizes the 8,568px '◻' fallback glyph, then restore it at 1x.
        let context = egui::Context::default();
        context.options_mut(|options| {
            options.zoom_with_keyboard = false;
            options.preload_font_glyphs = false;
        });
        let mut init_fonts = egui::FontDefinitions::default();
        apply_system_fonts_with_mask(
            &mut init_fonts,
            &loaded,
            all_fonts_mask(loaded.len()),
            |_, f| egui::FontData::from_owned(f.bytes.to_vec()),
        );
        context.set_fonts(init_fonts);

        let mut high_scale_input = egui::RawInput::default();
        high_scale_input.max_texture_side = Some(8192);
        high_scale_input.viewports.insert(
            egui::ViewportId::ROOT,
            egui::ViewportInfo {
                native_pixels_per_point: Some(40.0),
                ..Default::default()
            },
        );
        high_scale_input.screen_rect = Some(egui::Rect::from_min_size(
            egui::pos2(0.0, 0.0),
            egui::vec2(200.0, 100.0),
        ));
        let mask_high =
            ensure_fonts_safe_for_frame_inner(&context, &high_scale_input, &loaded, |_, f| {
                egui::FontData::from_owned(f.bytes.to_vec())
            });
        assert_eq!(
            mask_high, 0,
            "face with 8,568px implicit '◻' at 40x must be dropped before egui::Context::run"
        );
        let _ = context.run(high_scale_input, |ctx| {
            ctx.fonts(|f| {
                let _ = f.layout_no_wrap(
                    "ALICE".into(),
                    egui::FontId::proportional(18.0),
                    egui::Color32::WHITE,
                );
            });
        });

        let mut normal_input = egui::RawInput::default();
        normal_input.max_texture_side = Some(8192);
        normal_input.viewports.insert(
            egui::ViewportId::ROOT,
            egui::ViewportInfo {
                native_pixels_per_point: Some(1.0),
                ..Default::default()
            },
        );
        let mask_normal =
            ensure_fonts_safe_for_frame_inner(&context, &normal_input, &loaded, |_, f| {
                egui::FontData::from_owned(f.bytes.to_vec())
            });
        assert_eq!(
            mask_normal, 1,
            "face must be restored once native scale returns to safe range"
        );
    }

    #[test]
    fn stalled_primary_worker_preserves_general_han_fallback_and_applies_final_rule() {
        let dir = tempfile::tempdir().expect("tempdir");
        let general_path = dir.path().join("general-han-only.ttf");
        let sc_path = dir.path().join("static-sc.ttf");
        // Covers GENERAL_HAN_PROBES ('中','文','一') only — neither SC nor TC probes.
        fs::write(&general_path, build_minimal_ttf(&['中', '文', '一'], 700))
            .expect("write general han");
        fs::write(&sc_path, build_minimal_ttf(&['中', '文', '图', '标'], 700))
            .expect("write static sc");

        // Case 1: primary validates general-Han-only face then stalls; static is empty.
        // The pending general_han_fallback from the snapshot must be promoted and returned.
        let general_clone = general_path.clone();
        let preserved = run_discovery_with_static_fallback(
            PreferredCjkLocale::ZhCn,
            Duration::from_millis(240),
            Duration::from_millis(120),
            move |deadline, snapshot| {
                let mut selector =
                    FontSelector::with_snapshot(PreferredCjkLocale::ZhCn, Some(snapshot));
                selector.consider_candidates(
                    &[FontCandidate::with_index(&general_clone, 0)],
                    deadline,
                    0,
                );
                thread::sleep(Duration::from_millis(400));
                PrimaryDiscoveryResult {
                    has_primary_han: selector.has_primary_han(),
                    selection: selector.finish_snapshot(),
                    static_completed: false,
                }
            },
            |_deadline, _snapshot| SelectorSnapshot::default(),
        );
        assert_eq!(
            preserved.len(),
            1,
            "general-Han fallback validated before stall must survive when static is empty"
        );
        let parsed =
            FontRef::try_from_slice_and_index(&preserved[0].bytes, preserved[0].face_index)
                .expect("parse general han");
        assert_eq!(probe_glyph(&parsed, '一'), GlyphProbe::Valid);

        // Case 2: primary validates general-Han-only face then stalls; static finds SC.
        // Final selection rule must prefer the real SC face and not append general-Han fallback.
        let general_clone2 = general_path.clone();
        let sc_clone = sc_path.clone();
        let upgraded = run_discovery_with_static_fallback(
            PreferredCjkLocale::ZhCn,
            Duration::from_millis(240),
            Duration::from_millis(120),
            move |deadline, snapshot| {
                let mut selector =
                    FontSelector::with_snapshot(PreferredCjkLocale::ZhCn, Some(snapshot));
                selector.consider_candidates(
                    &[FontCandidate::with_index(&general_clone2, 0)],
                    deadline,
                    0,
                );
                thread::sleep(Duration::from_millis(400));
                PrimaryDiscoveryResult {
                    has_primary_han: selector.has_primary_han(),
                    selection: selector.finish_snapshot(),
                    static_completed: false,
                }
            },
            move |deadline, snapshot| {
                let mut selector =
                    FontSelector::with_snapshot(PreferredCjkLocale::ZhCn, Some(snapshot));
                selector.consider_candidates(
                    &[FontCandidate::with_index(&sc_clone, 0)],
                    deadline,
                    0,
                );
                selector.finish_snapshot()
            },
        );
        assert_eq!(
            upgraded.len(),
            1,
            "static SC should satisfy Han without general fallback"
        );
        let parsed_sc =
            FontRef::try_from_slice_and_index(&upgraded[0].bytes, upgraded[0].face_index)
                .expect("parse sc");
        assert_eq!(probe_glyph(&parsed_sc, '图'), GlyphProbe::Valid);

        // Case 3: both primary and static yield distinct general-Han-only faces.
        // Primary's pending general_han_fallback must take precedence over static's.
        let primary_general = dir.path().join("primary-general-only.ttf");
        let static_general = dir.path().join("static-general-only.ttf");
        fs::write(
            &primary_general,
            build_minimal_ttf(&['中', '文', '一', 'P'], 700),
        )
        .expect("write primary general");
        fs::write(
            &static_general,
            build_minimal_ttf(&['中', '文', '一', 'S'], 700),
        )
        .expect("write static general");
        let primary_gen_clone = primary_general.clone();
        let static_gen_clone = static_general.clone();
        let merged_general = run_discovery_with_static_fallback(
            PreferredCjkLocale::ZhCn,
            Duration::from_millis(240),
            Duration::from_millis(120),
            move |deadline, snapshot| {
                let mut selector =
                    FontSelector::with_snapshot(PreferredCjkLocale::ZhCn, Some(snapshot));
                selector.consider_candidates(
                    &[FontCandidate::with_index(&primary_gen_clone, 0)],
                    deadline,
                    0,
                );
                thread::sleep(Duration::from_millis(400));
                PrimaryDiscoveryResult {
                    has_primary_han: selector.has_primary_han(),
                    selection: selector.finish_snapshot(),
                    static_completed: false,
                }
            },
            move |deadline, snapshot| {
                let mut selector =
                    FontSelector::with_snapshot(PreferredCjkLocale::ZhCn, Some(snapshot));
                selector.consider_candidates(
                    &[FontCandidate::with_index(&static_gen_clone, 0)],
                    deadline,
                    0,
                );
                selector.finish_snapshot()
            },
        );
        assert_eq!(merged_general.len(), 1);
        let parsed_gen = FontRef::try_from_slice_and_index(
            &merged_general[0].bytes,
            merged_general[0].face_index,
        )
        .expect("parse merged general");
        assert_eq!(
            probe_glyph(&parsed_gen, 'P'),
            GlyphProbe::Valid,
            "primary general-Han fallback must win over static general-Han fallback"
        );
        assert_eq!(probe_glyph(&parsed_gen, 'S'), GlyphProbe::Missing);
    }

    #[test]
    fn full_selector_keeps_scanning_for_sc_plus_kana_to_complete_all_scripts() {
        let dir = tempfile::tempdir().expect("tempdir");
        let tc_only = dir.path().join("tc-only.ttf");
        let sc_only = dir.path().join("sc-only.ttf");
        let hangul_only = dir.path().join("hangul-only.ttf");
        let sc_kana = dir.path().join("sc-kana.ttf");
        fs::write(&tc_only, build_minimal_ttf(&['中', '文', '圖', '標'], 700))
            .expect("write tc only");
        fs::write(&sc_only, build_minimal_ttf(&['中', '文', '图', '标'], 700))
            .expect("write sc only");
        fs::write(&hangul_only, build_minimal_ttf(&['한', '가'], 700)).expect("write hangul");
        fs::write(
            &sc_kana,
            build_minimal_ttf(&['中', '文', '图', '标', 'あ', 'ア'], 700),
        )
        .expect("write sc+kana");

        for locale in [PreferredCjkLocale::ZhTw, PreferredCjkLocale::ZhHk] {
            let mut selector = FontSelector::new(locale);
            selector.consider_candidates(
                &[
                    FontCandidate::with_index(&tc_only, 0),
                    FontCandidate::with_index(&sc_only, 0),
                    FontCandidate::with_index(&hangul_only, 0),
                    FontCandidate::with_index(&sc_kana, 0),
                ],
                Instant::now() + Duration::from_secs(2),
                0,
            );
            let loaded = selector.finish();
            assert_eq!(loaded.len(), MAX_LOADED_FALLBACK_FONTS);
            let mut cov = ScriptCoverage::default();
            for (idx, item) in loaded.iter().enumerate() {
                let parsed =
                    FontRef::try_from_slice_and_index(&item.bytes, item.face_index).expect("parse");
                let CoverageCheck::Valid(c) = inspect_coverage(
                    &parsed,
                    &item.bytes,
                    item.face_index,
                    Instant::now() + Duration::from_secs(2),
                ) else {
                    panic!("loaded face must remain valid");
                };
                if idx == 0 {
                    assert!(
                        c.traditional_han,
                        "index 0 must remain TC face under {locale:?}"
                    );
                } else if idx == 1 {
                    assert!(
                        c.simplified_han && c.kana,
                        "index 1 must be SC+kana replacing redundant SC-only under {locale:?}"
                    );
                }
                cov = cov.union(c);
            }
            assert!(
                cov.covers_all_cjk_scripts(locale),
                "selector must not stop early at 3 faces before seeing SC+kana under {locale:?}: {cov:?}"
            );
        }
    }

    #[test]
    fn selector_consolidates_already_covered_scripts_to_free_a_fallback_slot() {
        let dir = tempfile::tempdir().expect("tempdir");
        let [tc, tc_ascii, sc, hangul, kana, tc_sc, sc_kana, sc_hangul] = [
            ("tc", &['中', '文', '圖', '標'][..]),
            ("tc-ascii", &['A', 'a', '0', '中', '文', '圖', '標'][..]),
            ("sc", &['中', '文', '图', '标'][..]),
            ("hangul", &['한', '가'][..]),
            ("kana", &['あ', 'ア'][..]),
            ("tc-sc", &['中', '文', '图', '标', '圖', '標'][..]),
            ("sc-kana", &['中', '文', '图', '标', 'あ', 'ア'][..]),
            ("sc-hangul", &['中', '文', '图', '标', '한', '가'][..]),
        ]
        .map(|(name, chars)| {
            let path = dir.path().join(format!("{name}.ttf"));
            fs::write(&path, build_minimal_ttf(chars, 700)).expect("write face");
            FontCandidate::with_index(path, 0)
        });

        let deadline = Instant::now() + Duration::from_secs(2);
        for locale in [PreferredCjkLocale::ZhTw, PreferredCjkLocale::ZhHk] {
            for (initial, mixed, last, mixed_idx) in [
                ([&tc, &sc, &hangul], &tc_sc, &kana, 0),
                ([&tc, &sc, &kana], &tc_sc, &hangul, 0),
                ([&tc, &sc, &kana], &sc_kana, &hangul, 1),
            ] {
                let snapshot = Arc::new(Mutex::new(SelectorSnapshot::default()));
                let mut selector = FontSelector::with_snapshot(locale, Some(Arc::clone(&snapshot)));
                selector.consider_candidates(&initial.map(Clone::clone), deadline, 0);
                let before = selector.covered();
                assert_eq!(selector.loaded.len(), 3);
                selector.consider_candidates(std::slice::from_ref(mixed), deadline, 0);
                assert_eq!(selector.loaded.len(), 2);
                assert_eq!(selector.covered(), before);
                assert_eq!(snapshot.lock().unwrap().loaded.len(), 2);

                selector.consider_candidates(std::slice::from_ref(last), deadline, 0);
                assert!(selector.covered().covers_all_cjk_scripts(locale));
                assert_eq!(selector.loaded.len(), MAX_LOADED_FALLBACK_FONTS);
                assert!(selector.loaded[0].coverage.traditional_han);
                assert_eq!(
                    &*selector.loaded[mixed_idx].font.bytes,
                    fs::read(&mixed.path).unwrap()
                );
            }

            for (first, third, fourth) in [
                (&tc, &hangul, &kana),
                (&tc, &kana, &hangul),
                (&tc_ascii, &hangul, &kana),
                (&tc_ascii, &kana, &hangul),
            ] {
                let snapshot = Arc::new(Mutex::new(SelectorSnapshot::default()));
                let mut selector = FontSelector::with_snapshot(locale, Some(Arc::clone(&snapshot)));
                selector.consider_candidates(
                    &[first, &sc, third, fourth].map(Clone::clone),
                    deadline,
                    0,
                );
                assert!(!selector.covered().covers_all_cjk_scripts(locale));
                let partial = snapshot.lock().unwrap().clone();
                assert_eq!(partial.evicted_reserve.len(), 1);
                assert_eq!(
                    &*partial.evicted_reserve[0].font.bytes,
                    fs::read(&fourth.path).unwrap()
                );

                let mut static_selector = FontSelector::new(locale);
                static_selector.consider_candidates(std::slice::from_ref(&tc_sc), deadline, 0);
                let static_selection = static_selector.finish_snapshot();
                let merged =
                    merge_retained_fonts(locale, partial.clone(), static_selection.clone());
                let merged_with_static_reserve =
                    merge_retained_fonts(locale, static_selection, partial);

                selector.consider_candidates(std::slice::from_ref(&tc_sc), deadline, 0);
                let published = snapshot.lock().unwrap();
                assert!(published.evicted_reserve.is_empty());
                assert!(selector.covered().covers_all_cjk_scripts(locale));
                assert_eq!(published.loaded.len(), MAX_LOADED_FALLBACK_FONTS);
                assert_eq!(
                    &*published.loaded[0].font.bytes,
                    fs::read(&tc_sc.path).unwrap()
                );
                for selection in [merged, merged_with_static_reserve] {
                    assert_eq!(selection.len(), MAX_LOADED_FALLBACK_FONTS);
                    for (merged, live) in selection.iter().zip(&published.loaded) {
                        assert_eq!(merged.bytes, live.font.bytes);
                    }
                }
            }
        }

        for (locale, preferred, mixed, last) in [
            (PreferredCjkLocale::Ja, &kana, &sc_kana, &hangul),
            (PreferredCjkLocale::Ko, &hangul, &sc_hangul, &kana),
        ] {
            let mut selector = FontSelector::new(locale);
            selector.consider_candidates(&[sc.clone(), preferred.clone()], deadline, 0);
            selector.consider_candidates(std::slice::from_ref(mixed), deadline, 0);
            assert_eq!(selector.loaded.len(), 1);
            selector.consider_candidates(std::slice::from_ref(last), deadline, 0);
            assert!(selector.covered().covers_all_cjk_scripts(locale));
            assert_eq!(
                &*selector.loaded[0].font.bytes,
                fs::read(&mixed.path).unwrap()
            );
        }
    }

    #[test]
    fn mixed_coverage_eviction_replaces_redundant_tc_only_face_with_sc_tc_to_keep_all_scripts() {
        let dir = tempfile::tempdir().expect("tempdir");
        let tc_only = dir.path().join("tc-only.ttf");
        let hangul_only = dir.path().join("hangul-only.ttf");
        let kana_only = dir.path().join("kana-only.ttf");
        let sc_tc = dir.path().join("sc-tc.ttf");
        fs::write(&tc_only, build_minimal_ttf(&['中', '文', '圖', '標'], 700))
            .expect("write tc only");
        fs::write(&hangul_only, build_minimal_ttf(&['한', '가'], 700)).expect("write hangul");
        fs::write(&kana_only, build_minimal_ttf(&['あ', 'ア'], 700)).expect("write kana");
        fs::write(
            &sc_tc,
            build_minimal_ttf(&['中', '文', '图', '标', '圖', '標'], 700),
        )
        .expect("write sc+tc");

        for locale in [PreferredCjkLocale::ZhTw, PreferredCjkLocale::ZhHk] {
            let mut selector = FontSelector::new(locale);
            selector.consider_candidates(
                &[
                    FontCandidate::with_index(&tc_only, 0),
                    FontCandidate::with_index(&hangul_only, 0),
                    FontCandidate::with_index(&kana_only, 0),
                    FontCandidate::with_index(&sc_tc, 0),
                ],
                Instant::now() + Duration::from_secs(2),
                0,
            );
            let loaded = selector.finish();
            assert_eq!(loaded.len(), MAX_LOADED_FALLBACK_FONTS);
            let mut cov = ScriptCoverage::default();
            for (idx, item) in loaded.iter().enumerate() {
                let parsed =
                    FontRef::try_from_slice_and_index(&item.bytes, item.face_index).expect("parse");
                let CoverageCheck::Valid(c) = inspect_coverage(
                    &parsed,
                    &item.bytes,
                    item.face_index,
                    Instant::now() + Duration::from_secs(2),
                ) else {
                    panic!("retained font must remain valid");
                };
                if idx == 0 {
                    assert!(
                        c.traditional_han && c.simplified_han,
                        "locale {locale:?}: SC+TC must move to index 0 when redundant TC-only is evicted"
                    );
                }
                cov = cov.union(c);
            }
            assert!(cov.traditional_han, "locale {locale:?}: must retain TC");
            assert!(cov.simplified_han, "locale {locale:?}: must retain SC");
            assert!(cov.kana, "locale {locale:?}: must retain kana");
            assert!(cov.hangul, "locale {locale:?}: must retain Hangul");
        }
    }

    #[test]
    fn traditional_chinese_locales_keep_tc_first_and_preserve_sc_in_all_orders() {
        let dir = tempfile::tempdir().expect("tempdir");
        let tc_path = dir.path().join("tc-only.ttf");
        let sc_path = dir.path().join("sc-only.ttf");
        let kana_path = dir.path().join("kana-only.ttf");
        let hangul_path = dir.path().join("hangul-only.ttf");
        fs::write(
            &tc_path,
            build_minimal_ttf(&['A', 'a', '0', '中', '文', '圖', '標'], 700),
        )
        .expect("write tc");
        fs::write(
            &sc_path,
            build_minimal_ttf(&['A', 'a', '0', '中', '文', '图', '标'], 700),
        )
        .expect("write sc");
        fs::write(&kana_path, build_minimal_ttf(&['あ', 'ア'], 700)).expect("write kana");
        fs::write(&hangul_path, build_minimal_ttf(&['한', '가'], 700)).expect("write hangul");

        for locale in [PreferredCjkLocale::ZhTw, PreferredCjkLocale::ZhHk] {
            for (label, candidates, expected_len) in [
                (
                    "tc-then-sc",
                    vec![
                        FontCandidate::with_index(&tc_path, 0),
                        FontCandidate::with_index(&sc_path, 0),
                    ],
                    2,
                ),
                (
                    "sc-then-tc",
                    vec![
                        FontCandidate::with_index(&sc_path, 0),
                        FontCandidate::with_index(&tc_path, 0),
                    ],
                    2,
                ),
                (
                    "sc-kana-hangul-tc",
                    vec![
                        FontCandidate::with_index(&sc_path, 0),
                        FontCandidate::with_index(&kana_path, 0),
                        FontCandidate::with_index(&hangul_path, 0),
                        FontCandidate::with_index(&tc_path, 0),
                    ],
                    MAX_LOADED_FALLBACK_FONTS,
                ),
                (
                    "kana-hangul-sc-tc",
                    vec![
                        FontCandidate::with_index(&kana_path, 0),
                        FontCandidate::with_index(&hangul_path, 0),
                        FontCandidate::with_index(&sc_path, 0),
                        FontCandidate::with_index(&tc_path, 0),
                    ],
                    MAX_LOADED_FALLBACK_FONTS,
                ),
                (
                    "kana-hangul-tc-sc",
                    vec![
                        FontCandidate::with_index(&kana_path, 0),
                        FontCandidate::with_index(&hangul_path, 0),
                        FontCandidate::with_index(&tc_path, 0),
                        FontCandidate::with_index(&sc_path, 0),
                    ],
                    MAX_LOADED_FALLBACK_FONTS,
                ),
            ] {
                let mut selector = FontSelector::new(locale);
                selector.consider_candidates(
                    &candidates,
                    Instant::now() + Duration::from_secs(2),
                    0,
                );
                let loaded = selector.finish();
                assert_eq!(
                    loaded.len(),
                    expected_len,
                    "locale {locale:?} ({label}) unexpected loaded count"
                );
                let primary =
                    FontRef::try_from_slice_and_index(&loaded[0].bytes, loaded[0].face_index)
                        .expect("parse primary TC font");
                assert_eq!(
                    probe_glyph(&primary, '圖'),
                    GlyphProbe::Valid,
                    "locale {locale:?} ({label}) index 0 must cover TC"
                );
                assert_eq!(
                    probe_glyph(&primary, '图'),
                    GlyphProbe::Missing,
                    "locale {locale:?} ({label}) index 0 must be the TC face"
                );
                let fallback =
                    FontRef::try_from_slice_and_index(&loaded[1].bytes, loaded[1].face_index)
                        .expect("parse fallback SC font");
                assert_eq!(
                    probe_glyph(&fallback, '图'),
                    GlyphProbe::Valid,
                    "locale {locale:?} ({label}) index 1 must preserve SC fallback"
                );
            }
        }
    }

    #[test]
    fn mixed_coverage_eviction_drops_redundant_face_and_retains_all_scripts() {
        let dir = tempfile::tempdir().expect("tempdir");
        let sc_path = dir.path().join("sc-only.ttf");
        let hangul_path = dir.path().join("hangul-only.ttf");
        let kana_path = dir.path().join("kana-only.ttf");
        let tc_hangul_path = dir.path().join("tc-plus-hangul.ttf");

        fs::write(
            &sc_path,
            build_minimal_ttf(&['A', 'a', '0', '中', '文', '图', '标'], 700),
        )
        .expect("write sc");
        fs::write(&hangul_path, build_minimal_ttf(&['한', '가'], 700)).expect("write hangul");
        fs::write(&kana_path, build_minimal_ttf(&['あ', 'ア'], 700)).expect("write kana");
        fs::write(
            &tc_hangul_path,
            build_minimal_ttf(&['A', 'a', '0', '中', '文', '圖', '標', '한', '가'], 700),
        )
        .expect("write tc+hangul");

        for locale in [PreferredCjkLocale::ZhTw, PreferredCjkLocale::ZhHk] {
            let mut selector = FontSelector::new(locale);
            selector.consider_candidates(
                &[
                    FontCandidate::with_index(&sc_path, 0),
                    FontCandidate::with_index(&hangul_path, 0),
                    FontCandidate::with_index(&kana_path, 0),
                    FontCandidate::with_index(&tc_hangul_path, 0),
                ],
                Instant::now() + Duration::from_secs(2),
                0,
            );
            let covered = selector.covered();
            assert!(
                covered.covers_all_cjk_scripts(locale),
                "locale {locale:?} must evict redundant Hangul-only face and retain all four scripts: {covered:?}"
            );
            let loaded = selector.finish();
            assert_eq!(loaded.len(), MAX_LOADED_FALLBACK_FONTS);
            let primary = FontRef::try_from_slice_and_index(&loaded[0].bytes, loaded[0].face_index)
                .expect("parse TC+Hangul");
            let secondary =
                FontRef::try_from_slice_and_index(&loaded[1].bytes, loaded[1].face_index)
                    .expect("parse SC");
            let tertiary =
                FontRef::try_from_slice_and_index(&loaded[2].bytes, loaded[2].face_index)
                    .expect("parse kana");
            assert_eq!(probe_glyph(&primary, '圖'), GlyphProbe::Valid);
            assert_eq!(probe_glyph(&primary, '한'), GlyphProbe::Valid);
            assert_eq!(probe_glyph(&secondary, '图'), GlyphProbe::Valid);
            assert_eq!(probe_glyph(&tertiary, 'あ'), GlyphProbe::Valid);
        }
    }

    #[test]
    fn directory_discovery_continues_after_primary_han_is_covered() {
        let initial = tempfile::tempdir().expect("tempdir");
        let candidates = [
            ("tc.ttf", &['中', '文', '圖', '標'][..]),
            ("sc.ttf", &['中', '文', '图', '标'][..]),
            ("hangul.ttf", &['한', '가'][..]),
        ]
        .map(|(name, chars)| {
            let path = initial.path().join(name);
            fs::write(&path, build_minimal_ttf(chars, 700)).expect("write initial face");
            FontCandidate::with_index(path, 0)
        });
        let directory = tempfile::tempdir().expect("tempdir");
        fs::write(
            directory.path().join("sc-kana.ttf"),
            build_minimal_ttf(&['中', '文', '图', '标', 'あ', 'ア'], 700),
        )
        .expect("write directory-only face");

        for locale in [PreferredCjkLocale::ZhTw, PreferredCjkLocale::ZhHk] {
            let deadline = Instant::now() + Duration::from_secs(2);
            let mut selector = FontSelector::new(locale);
            selector.consider_candidates(&candidates, deadline, 0);
            assert!(selector.has_primary_han());
            assert!(!selector.is_complete());
            assert!(!selector.covered().kana);

            selector.consider_directories(&[directory.path().to_path_buf()], deadline);
            assert!(selector.covered().covers_all_cjk_scripts(locale));
            assert_eq!(selector.loaded.len(), MAX_LOADED_FALLBACK_FONTS);
            assert!(selector.loaded[0].coverage.traditional_han);
            assert!(selector.loaded[1].coverage.simplified_han && selector.loaded[1].coverage.kana);
        }
    }

    #[test]
    fn directory_collection_supplies_kana_when_higher_scoring_sc_face_is_redundant() {
        let initial = tempfile::tempdir().expect("tempdir");
        let sc_ttf = build_minimal_ttf(&['中', '文', '图', '标'], 700);
        let sc_path = initial.path().join("sc.ttf");
        let hangul_path = initial.path().join("hangul.ttf");
        fs::write(&sc_path, &sc_ttf).expect("write sc face");
        fs::write(&hangul_path, build_minimal_ttf(&['한', '가'], 700)).expect("write hangul face");
        let directory = tempfile::tempdir().expect("tempdir");
        let ttc_path = directory.path().join("sc-and-kana.ttc");
        let kana_ttf = build_minimal_ttf(&['あ', 'ア'], 700);
        fs::write(&ttc_path, build_ttc(&[&sc_ttf, &kana_ttf])).expect("write collection");

        let locale = PreferredCjkLocale::ZhCn;
        let deadline = Instant::now() + Duration::from_secs(2);
        let mut selector = FontSelector::new(locale);
        selector.consider_candidates(
            &[
                FontCandidate::with_index(sc_path, 0),
                FontCandidate::with_index(hangul_path, 0),
            ],
            deadline,
            0,
        );
        assert!(selector.has_primary_han());
        assert!(!selector.covered().kana);
        selector.consider_directories(&[directory.path().to_path_buf()], deadline);
        assert!(selector.covered().covers_all_cjk_scripts(locale));
        assert_eq!(selector.loaded.len(), MAX_LOADED_FALLBACK_FONTS);
        assert_eq!(selector.loaded[2].font.face_index, 1);
        assert!(selector.loaded[2].coverage.kana);
        assert_eq!(selector.reads_remaining, MAX_CANDIDATE_FILE_READS - 3);

        let mut selector = FontSelector::new(locale);
        selector.consider_directories(&[directory.path().to_path_buf()], deadline);
        let [sc, kana] = selector.loaded.as_slice() else {
            panic!("both collection faces must be retained")
        };
        assert_eq!((sc.font.face_index, kana.font.face_index), (0, 1));
        assert!(Arc::ptr_eq(&sc.font.bytes, &kana.font.bytes));
        assert_eq!(selector.reads_remaining, MAX_CANDIDATE_FILE_READS - 1);
    }

    #[test]
    fn stalled_collection_face_preserves_validated_face_with_or_without_static_fallback() {
        let dir = tempfile::tempdir().expect("tempdir");
        let collection_path = dir.path().join("sc-and-kana.ttc");
        let static_path = dir.path().join("static-tc.ttf");
        let sc = build_minimal_ttf(&['中', '文', '图', '标'], 700);
        let kana = build_minimal_ttf(&['あ', 'ア'], 700);
        let collection_bytes = build_ttc(&[&sc, &kana]);
        let static_bytes = build_minimal_ttf(&['中', '文', '圖', '標'], 700);
        fs::write(&collection_path, &collection_bytes).expect("write collection");
        fs::write(&static_path, &static_bytes).expect("write static TC");

        let locale = PreferredCjkLocale::ZhTw;
        for with_static in [false, true] {
            let collection = FontCandidate::any_face(&collection_path);
            let static_tc = FontCandidate::with_index(&static_path, 0);
            let (reached_tx, reached_rx) = mpsc::channel();
            let (release_tx, release_rx) = mpsc::channel::<()>();
            let result = run_discovery_with_static_fallback(
                locale,
                Duration::from_millis(750),
                Duration::from_millis(550),
                move |deadline, snapshot| {
                    BEFORE_SECOND_COLLECTION_FACE.with(|hook| {
                        hook.replace(Some(Box::new(move || {
                            reached_tx.send(()).expect("signal second face probe");
                            let _ = release_rx.recv();
                        })));
                    });
                    let mut selector = FontSelector::with_snapshot(locale, Some(snapshot));
                    selector.consider_candidates(&[collection], deadline, 0);
                    PrimaryDiscoveryResult {
                        has_primary_han: selector.has_primary_han(),
                        selection: selector.finish_snapshot(),
                        static_completed: false,
                    }
                },
                move |deadline, snapshot| {
                    let mut selector = FontSelector::with_snapshot(locale, Some(snapshot));
                    if with_static {
                        selector.consider_candidates(&[static_tc], deadline, 0);
                    }
                    selector.finish_snapshot()
                },
            );
            reached_rx.try_recv().expect("worker reached face 1");
            drop(release_tx); // The worker could not finish its probe before the coordinator returned.
            assert_eq!(result.len(), if with_static { 2 } else { 1 });
            if with_static {
                assert_eq!(&*result[0].bytes, static_bytes);
            }
            let preserved = result.last().expect("preserved collection face");
            assert_eq!(&*preserved.bytes, collection_bytes);
            assert_eq!(preserved.face_index, 0);
        }
    }

    #[test]
    fn probe_candidate_faces_reports_stable_locale_order_as_faces_validate() {
        let kana = build_minimal_ttf(&['あ', 'ア'], 700);
        let hangul = build_minimal_ttf(&['한', '가'], 700);
        let sc = build_minimal_ttf(&['中', '文', '图', '标'], 700);
        let bytes: Arc<[u8]> = Arc::from(build_ttc(&[&kana, &hangul, &sc]));
        let deadline = Instant::now() + Duration::from_secs(2);
        let mut published = Vec::new();
        let attempt = probe_candidate_faces(
            0..3,
            PreferredCjkLocale::ZhTw,
            |index| select_face_from_bytes(&bytes, index, deadline),
            |faces| {
                assert!(faces
                    .iter()
                    .all(|face| Arc::ptr_eq(&face.font.bytes, &bytes)));
                published.push(
                    faces
                        .iter()
                        .map(|face| face.font.face_index)
                        .collect::<Vec<_>>(),
                );
            },
        );
        assert_eq!(published, [vec![0], vec![0, 1], vec![2, 0, 1]]);
        assert_eq!(
            attempt
                .faces
                .iter()
                .map(|face| face.font.face_index)
                .collect::<Vec<_>>(),
            published[2]
        );
    }

    #[test]
    fn collection_validation_timeout_preserves_completed_faces_and_retries_only_remaining_indices()
    {
        let directory = tempfile::tempdir().expect("tempdir");
        let path = directory.path().join("partial.ttc");
        let sc = build_minimal_ttf(&['中', '文', '图', '标'], 700);
        let latin = build_minimal_ttf(&['A', 'a', '0'], 700);
        let kana = build_minimal_ttf(&['あ', 'ア'], 700);
        let hangul = build_minimal_ttf(&['한', '가'], 700);
        let bytes: Arc<[u8]> = Arc::from(build_ttc(&[&sc, &latin, &kana, &hangul]));
        fs::write(&path, &bytes).expect("write collection");
        let canonical_path = fs::canonicalize(&path).expect("canonical collection path");
        let locale = PreferredCjkLocale::ZhCn;
        let deadline = Instant::now() + Duration::from_secs(2);
        let mut selector = FontSelector::new(locale);

        // An earlier indexed source (e.g. Fontconfig) and an unindexed scan
        // share the same per-face keys. Expire at face 2 without relying on wall-clock timing.
        selector.consider_candidates(&[FontCandidate::with_index(&path, 1)], deadline, 0);
        let attempt = probe_candidate_faces(
            [0, 2, 3].into_iter(),
            locale,
            |index| {
                let face_deadline = if index == 2 { Instant::now() } else { deadline };
                select_face_from_bytes(&bytes, index, face_deadline)
            },
            |_| {},
        );
        assert!(attempt.deadline_expired);
        assert_eq!(attempt.completed_indices, [0]);
        selector.apply_candidate_attempt(canonical_path.clone(), None, attempt);
        assert!(selector.has_primary_han());
        assert_eq!(
            selector.seen[&canonical_path],
            HashSet::from([Some(0), Some(1)])
        );

        let candidate = FontCandidate::any_face(path);
        let attempt = try_load_candidate_with_deadlines(
            &candidate,
            locale,
            &mut selector.reads_remaining,
            deadline,
            deadline,
            selector.seen.get(&canonical_path),
            |_| {},
        );
        assert!(!attempt.deadline_expired);
        assert_eq!(attempt.completed_indices, [2, 3]);
        selector.apply_candidate_attempt(canonical_path.clone(), None, attempt);
        assert!(selector.covered().covers_all_cjk_scripts(locale));
        assert_eq!(
            selector.seen[&canonical_path],
            HashSet::from([Some(0), Some(1), Some(2), Some(3), None])
        );
    }

    #[test]
    fn directory_fallback_selects_nonzero_cjk_face_in_collection_and_renders_in_egui() {
        let dir = tempfile::tempdir().expect("tempdir");
        let latin_ttf = build_minimal_ttf(&['A', 'a', '0', 'B'], 700);
        let sc_ttf = build_minimal_ttf(&['A', 'a', '0', '中', '文', '图', '标'], 700);
        let mixed_ttc = build_ttc(&[&latin_ttf, &sc_ttf]);
        let ttc_path = dir.path().join("custom-mixed.ttc");
        fs::write(&ttc_path, &mixed_ttc).expect("write mixed ttc");

        let deadline = Instant::now() + Duration::from_secs(2);
        let scanned = scan_font_directories(&[dir.path().to_path_buf()], deadline);
        assert_eq!(scanned, vec![FontCandidate::any_face(&ttc_path)]);

        let mut selector = FontSelector::new(PreferredCjkLocale::ZhCn);
        selector.consider_candidates(&scanned, deadline, 0);
        let loaded = selector.finish();
        assert_eq!(loaded.len(), 1);
        assert_eq!(
            loaded[0].face_index, 1,
            "must select nonzero CJK face 1 over Latin face 0"
        );

        let mut fonts = egui::FontDefinitions::default();
        let mut data = egui::FontData::from_owned(loaded[0].bytes.to_vec());
        data.index = loaded[0].face_index;
        fonts.font_data.insert("tagger-cjk".into(), data.into());
        insert_loaded_font_names(&mut fonts, &["tagger-cjk".into()], loaded[0].has_ascii);

        let context = egui::Context::default();
        context.set_fonts(fonts);
        let mut input = egui::RawInput::default();
        input.screen_rect = Some(egui::Rect::from_min_size(
            egui::pos2(0.0, 0.0),
            egui::vec2(400.0, 200.0),
        ));
        let mut missing_glyph_uv = None;
        let mut han_uvs = Vec::new();
        let _ = context.run(input, |ctx| {
            let font_id = egui::FontId::proportional(16.0);
            ctx.fonts(|f| {
                let replacement = f.layout_no_wrap(
                    "\u{FFFD}".to_string(),
                    font_id.clone(),
                    egui::Color32::WHITE,
                );
                missing_glyph_uv = replacement.rows[0].glyphs.first().map(|g| g.uv_rect);

                let han = f.layout_no_wrap(
                    "中文图标".to_string(),
                    font_id.clone(),
                    egui::Color32::WHITE,
                );
                han_uvs = han.rows[0]
                    .glyphs
                    .iter()
                    .map(|g| (g.chr, g.uv_rect, g.size()))
                    .collect();
            });
        });

        assert_eq!(han_uvs.len(), 4);
        for (ch, uv, size) in han_uvs {
            assert!(
                size.x > 0.0 && size.y > 0.0,
                "glyph for {ch} must have non-zero rendered size"
            );
            assert_ne!(
                Some(uv),
                missing_glyph_uv,
                "glyph for {ch} must not fall back to tofu replacement glyph"
            );
        }
    }

    #[test]
    fn font_family_insertion_preserves_hack_for_monospace_and_respects_ascii() {
        let mut fonts_with_ascii = egui::FontDefinitions::default();
        insert_loaded_font_names(
            &mut fonts_with_ascii,
            &["tagger-cjk".into(), "tagger-cjk-fallback-1".into()],
            true,
        );
        let prop = &fonts_with_ascii.families[&egui::FontFamily::Proportional];
        assert_eq!(prop[0], "tagger-cjk");
        assert_eq!(prop[1], "tagger-cjk-fallback-1");
        let mono = &fonts_with_ascii.families[&egui::FontFamily::Monospace];
        assert_eq!(mono[0], "Hack");
        assert_eq!(mono[1], "tagger-cjk");
        assert_eq!(mono[2], "tagger-cjk-fallback-1");

        let mut fonts_cjk_only = egui::FontDefinitions::default();
        insert_loaded_font_names(&mut fonts_cjk_only, &["tagger-cjk".into()], false);
        let prop_cjk_only = &fonts_cjk_only.families[&egui::FontFamily::Proportional];
        assert_eq!(prop_cjk_only[0], "Ubuntu-Light");
        assert_eq!(prop_cjk_only[1], "tagger-cjk");
    }

    #[test]
    fn directory_scan_prioritizes_cjk_names_and_survives_symlink_cycles() {
        let dir = tempfile::tempdir().expect("tempdir");
        let sub = dir.path().join("nested");
        fs::create_dir(&sub).expect("mkdir");
        let latin = dir.path().join("DejaVuSans.ttf");
        let cjk = sub.join("NotoSansCJK-Regular.ttc");
        let ignored = dir.path().join("readme.txt");
        fs::write(&latin, b"dummy").expect("write latin");
        fs::write(&cjk, b"dummy").expect("write cjk");
        fs::write(&ignored, b"dummy").expect("write txt");

        #[cfg(unix)]
        std::os::unix::fs::symlink(dir.path(), sub.join("loop")).expect("symlink cycle");

        let scanned = scan_font_directories(
            &[dir.path().to_path_buf()],
            Instant::now() + Duration::from_secs(2),
        );
        assert_eq!(
            scanned,
            vec![
                FontCandidate::any_face(&cjk),
                FontCandidate::with_index(&latin, 0),
            ]
        );
    }

    #[test]
    fn host_system_font_discovery_smoke_test() {
        let context = egui::Context::default();
        let mut fonts = egui::FontDefinitions::default();
        install_system_fonts(&mut fonts);
        let loaded_any = fonts.font_data.contains_key("tagger-cjk");
        context.set_fonts(fonts);
        let mut input = egui::RawInput::default();
        input.screen_rect = Some(egui::Rect::from_min_size(
            egui::pos2(0.0, 0.0),
            egui::vec2(400.0, 200.0),
        ));
        let _ = context.run(input, |ctx| {
            egui::CentralPanel::default().show(ctx, |ui| {
                ui.label("原图查看器 标签 33 霊夢 カンス 한");
            });
        });
        if loaded_any {
            let discovered = discover_and_load_system_fonts();
            assert!(!discovered.is_empty());
            let any_cjk = discovered.iter().any(|font| {
                FontRef::try_from_slice_and_index(&font.bytes, font.face_index)
                    .ok()
                    .map(|f| {
                        matches!(
                            inspect_coverage(
                                &f,
                                &font.bytes,
                                font.face_index,
                                Instant::now() + Duration::from_secs(2),
                            ),
                            CoverageCheck::Valid(c) if c.has_any_cjk()
                        )
                    })
                    .unwrap_or(false)
            });
            assert!(
                any_cjk,
                "discovered fonts must cover at least one CJK script"
            );
        }
    }
}
