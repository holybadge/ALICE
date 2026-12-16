use super::{ViewerAccentPalette, ViewerTheme};
use std::path::PathBuf;

#[derive(Clone, Copy)]
pub(super) struct ViewerPalette {
    pub(super) canvas: wgpu::Color,

    pub(super) panel: egui::Color32,
    pub(super) header: egui::Color32,
    pub(super) surface: egui::Color32,
    pub(super) surface_hover: egui::Color32,
    pub(super) text: egui::Color32,
    pub(super) muted_text: egui::Color32,
    pub(super) error_text: egui::Color32,
    pub(super) border: egui::Color32,
    pub(super) accent: egui::Color32,
    pub(super) accent_surface: egui::Color32,
    pub(super) selection: egui::Color32,
    pub(super) selection_surface: egui::Color32,
    pub(super) danger_hover: egui::Color32,
    pub(super) role_tag: egui::Color32,
    pub(super) rating_tag: egui::Color32,
    pub(super) regular_tag: egui::Color32,
}

pub(super) fn viewer_palette(
    theme: ViewerTheme,
    accent_palette: ViewerAccentPalette,
) -> ViewerPalette {
    let mut palette = match theme {
        ViewerTheme::Light => ViewerPalette {
            canvas: wgpu::Color {
                r: 0.925,
                g: 0.937,
                b: 0.945,
                a: 1.0,
            },

            panel: egui::Color32::from_rgb(242, 245, 247),
            header: egui::Color32::from_rgb(248, 250, 251),
            surface: egui::Color32::from_rgb(232, 237, 240),
            surface_hover: egui::Color32::from_rgb(215, 224, 228),
            text: egui::Color32::from_rgb(35, 39, 42),
            muted_text: egui::Color32::from_rgb(88, 96, 104),
            error_text: egui::Color32::from_rgb(166, 44, 37),
            border: egui::Color32::from_rgb(205, 209, 212),
            accent: egui::Color32::from_rgb(196, 147, 33),
            accent_surface: egui::Color32::from_rgb(240, 222, 170),
            selection: egui::Color32::from_rgb(83, 111, 173),
            selection_surface: egui::Color32::from_rgb(219, 227, 242),
            danger_hover: egui::Color32::from_rgb(232, 214, 212),
            role_tag: egui::Color32::from_rgb(199, 214, 234),
            rating_tag: egui::Color32::from_rgb(236, 201, 204),
            regular_tag: egui::Color32::from_rgb(232, 233, 231),
        },
        ViewerTheme::Dark => ViewerPalette {
            canvas: wgpu::Color {
                r: 0.035,
                g: 0.04,
                b: 0.045,
                a: 1.0,
            },

            panel: egui::Color32::from_rgb(31, 35, 39),
            header: egui::Color32::from_rgb(24, 27, 30),
            surface: egui::Color32::from_rgb(48, 53, 59),
            surface_hover: egui::Color32::from_rgb(63, 70, 77),
            text: egui::Color32::from_rgb(225, 228, 231),
            muted_text: egui::Color32::from_rgb(174, 181, 188),
            error_text: egui::Color32::from_rgb(255, 153, 143),
            border: egui::Color32::from_rgb(66, 71, 76),
            accent: egui::Color32::from_rgb(255, 218, 120),
            accent_surface: egui::Color32::from_rgb(91, 72, 32),
            selection: egui::Color32::from_rgb(145, 166, 214),
            selection_surface: egui::Color32::from_rgb(64, 85, 126),
            danger_hover: egui::Color32::from_rgb(88, 52, 52),
            role_tag: egui::Color32::from_rgb(62, 94, 130),
            rating_tag: egui::Color32::from_rgb(120, 74, 82),
            regular_tag: egui::Color32::from_rgb(52, 55, 58),
        },
    };
    let (accent, accent_surface, selection, selection_surface, role_tag, rating_tag) =
        match (theme, accent_palette) {
            (ViewerTheme::Light, ViewerAccentPalette::Gold) => (
                (196, 147, 33),
                (240, 222, 170),
                (83, 111, 173),
                (219, 227, 242),
                (199, 214, 234),
                (236, 201, 204),
            ),
            (ViewerTheme::Dark, ViewerAccentPalette::Gold) => (
                (255, 218, 120),
                (91, 72, 32),
                (145, 166, 214),
                (64, 85, 126),
                (62, 94, 130),
                (120, 74, 82),
            ),
            (ViewerTheme::Light, ViewerAccentPalette::Red) => (
                (214, 109, 114),
                (240, 210, 213),
                (155, 120, 38),
                (233, 215, 157),
                (233, 217, 171),
                (237, 195, 200),
            ),
            (ViewerTheme::Dark, ViewerAccentPalette::Red) => (
                (217, 104, 111),
                (100, 54, 60),
                (216, 183, 103),
                (106, 90, 48),
                (110, 90, 49),
                (116, 52, 62),
            ),
            (ViewerTheme::Light, ViewerAccentPalette::Pink) => (
                (228, 154, 160),
                (244, 214, 214),
                (39, 125, 165),
                (189, 226, 239),
                (198, 228, 239),
                (238, 199, 205),
            ),
            (ViewerTheme::Dark, ViewerAccentPalette::Pink) => (
                (233, 155, 154),
                (106, 69, 75),
                (104, 190, 218),
                (31, 83, 108),
                (40, 94, 120),
                (120, 67, 80),
            ),
            (ViewerTheme::Light, ViewerAccentPalette::Blue) => (
                (131, 174, 213),
                (212, 225, 240),
                (33, 141, 156),
                (190, 231, 234),
                (191, 228, 234),
                (236, 196, 204),
            ),
            (ViewerTheme::Dark, ViewerAccentPalette::Blue) => (
                (118, 168, 214),
                (53, 84, 116),
                (102, 213, 222),
                (29, 91, 107),
                (39, 106, 120),
                (113, 68, 83),
            ),
            (ViewerTheme::Light, ViewerAccentPalette::White) => (
                (170, 179, 216),
                (227, 230, 243),
                (163, 63, 105),
                (235, 196, 212),
                (214, 232, 246),
                (236, 200, 215),
            ),
            (ViewerTheme::Dark, ViewerAccentPalette::White) => (
                (203, 211, 242),
                (77, 82, 104),
                (224, 131, 166),
                (113, 57, 90),
                (72, 92, 120),
                (118, 68, 92),
            ),
            (ViewerTheme::Light, ViewerAccentPalette::Green) => (
                (167, 187, 103),
                (225, 232, 200),
                (65, 111, 168),
                (197, 215, 235),
                (197, 216, 235),
                (226, 203, 212),
            ),
            (ViewerTheme::Dark, ViewerAccentPalette::Green) => (
                (168, 191, 91),
                (76, 88, 41),
                (121, 166, 216),
                (53, 87, 124),
                (62, 96, 131),
                (107, 83, 96),
            ),
        };
    palette.accent = egui::Color32::from_rgb(accent.0, accent.1, accent.2);
    palette.accent_surface =
        egui::Color32::from_rgb(accent_surface.0, accent_surface.1, accent_surface.2);
    palette.selection = egui::Color32::from_rgb(selection.0, selection.1, selection.2);
    palette.selection_surface = egui::Color32::from_rgb(
        selection_surface.0,
        selection_surface.1,
        selection_surface.2,
    );
    palette.role_tag = egui::Color32::from_rgb(role_tag.0, role_tag.1, role_tag.2);
    palette.rating_tag = egui::Color32::from_rgb(rating_tag.0, rating_tag.1, rating_tag.2);
    palette
}

pub(super) fn apply_theme(
    context: &egui::Context,
    theme: ViewerTheme,
    accent_palette: ViewerAccentPalette,
) {
    let palette = viewer_palette(theme, accent_palette);
    // set_visuals only edits the currently selected egui style. Pin the theme
    // to the resolved application preference so winit's OS theme cannot switch
    // default labels/popups to light colors over our explicitly dark panels.
    context.set_theme(if theme == ViewerTheme::Light {
        egui::Theme::Light
    } else {
        egui::Theme::Dark
    });
    let mut visuals = if theme == ViewerTheme::Light {
        egui::Visuals::light()
    } else {
        egui::Visuals::dark()
    };
    visuals.panel_fill = palette.panel;
    visuals.window_fill = palette.panel;
    visuals.widgets.noninteractive.bg_fill = palette.panel;
    visuals.widgets.noninteractive.weak_bg_fill = palette.panel;
    visuals.widgets.noninteractive.bg_stroke.color = palette.border;
    visuals.widgets.noninteractive.fg_stroke.color = palette.text;
    visuals.widgets.inactive.bg_fill = palette.surface;
    visuals.widgets.inactive.weak_bg_fill = palette.surface;
    visuals.widgets.inactive.fg_stroke.color = palette.text;
    visuals.widgets.hovered.bg_fill = palette.surface_hover;
    visuals.widgets.hovered.weak_bg_fill = palette.surface_hover;
    visuals.widgets.hovered.fg_stroke.color = palette.text;
    visuals.widgets.inactive.bg_stroke.color = palette.border;
    visuals.widgets.hovered.bg_stroke.color = palette.accent;
    visuals.widgets.active.bg_stroke.color = palette.accent;
    visuals.widgets.active.bg_fill = palette.accent_surface;
    visuals.widgets.active.weak_bg_fill = palette.accent_surface;
    visuals.widgets.active.fg_stroke.color = palette.text;
    visuals.widgets.open.bg_fill = palette.surface;
    visuals.widgets.open.weak_bg_fill = palette.surface;
    visuals.widgets.open.bg_stroke.color = palette.accent;
    visuals.widgets.open.fg_stroke.color = palette.text;
    visuals.selection.bg_fill = palette.selection_surface;
    // egui uses this stroke for selected text as well as its outline. The
    // accent's decorative color is not a readable text color in every palette.
    visuals.selection.stroke.color = palette.text;
    visuals.window_stroke.color = palette.border;
    visuals.extreme_bg_color = palette.header;
    visuals.faint_bg_color = palette.surface;
    visuals.code_bg_color = palette.surface;
    visuals.error_fg_color = palette.error_text;
    context.set_visuals(visuals);
}

pub(super) fn configure_egui(context: &egui::Context) {
    let mut font_candidates = Vec::<PathBuf>::new();
    #[cfg(target_os = "windows")]
    if let Some(windows_directory) = std::env::var_os("WINDIR") {
        let fonts = PathBuf::from(windows_directory).join("Fonts");
        font_candidates.push(fonts.join("msyh.ttc"));
        font_candidates.push(fonts.join("simhei.ttf"));
    }
    font_candidates.extend([
        PathBuf::from("/usr/share/fonts/中文/思源黑体宋体/SourceHanSansCN-Regular.otf"),
        PathBuf::from("/usr/share/fonts/中文/Noto/NotoSansCJKsc-VF.ttf"),
        PathBuf::from("/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc"),
        PathBuf::from("/usr/share/fonts/truetype/wqy/wqy-zenhei.ttc"),
    ]);
    let mut fonts = egui::FontDefinitions::default();
    if let Some(bytes) = font_candidates
        .iter()
        .find_map(|path| std::fs::read(path).ok())
    {
        fonts.font_data.insert(
            "tagger-cjk".into(),
            egui::FontData::from_owned(bytes).into(),
        );
        for family in [egui::FontFamily::Proportional, egui::FontFamily::Monospace] {
            fonts
                .families
                .entry(family)
                .or_default()
                .insert(0, "tagger-cjk".into());
        }
    }
    context.set_fonts(fonts);

    apply_theme(context, ViewerTheme::Dark, ViewerAccentPalette::Gold);
}
