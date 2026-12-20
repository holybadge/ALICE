mod app;
mod color_profile;
mod decode;
mod fonts;
mod geometry;
mod gpu;
mod mipmap;
pub(crate) mod sidebar;
mod theme;
mod ui;
mod widgets;

pub(crate) const UI_LANGUAGE: &str = "ALICE_VIEWER_UI_LANGUAGE";

// Each viewer runs in a separate process with the language chosen at launch.
fn text(zh: &'static str, en: &'static str) -> &'static str {
    static ENGLISH: std::sync::LazyLock<bool> =
        std::sync::LazyLock::new(|| std::env::var(UI_LANGUAGE).as_deref() == Ok("en"));
    if *ENGLISH {
        en
    } else {
        zh
    }
}

use app::ViewerApp;
pub(crate) use decode::decode_image;
pub(crate) use geometry::StartupBounds;
use gpu::ViewUniform;
use serde::{Deserialize, Serialize};
use std::{
    io::{self, BufRead},
    path::PathBuf,
    thread,
};
#[cfg(test)]
use theme::{apply_theme, viewer_palette};
#[cfg(test)]
use ui::{draw_interface, resize_direction, ViewerViewFlags};
#[cfg(test)]
use widgets::{detail_tag, rotation_path};
use winit::event_loop::EventLoop;

pub(super) const SIDEBAR_WIDTH: f32 = 340.0;
// Keep in sync with the vertex shader.
pub(super) const FIT_FRACTION: f32 = 0.92;
pub(super) const TITLE_BAR_HEIGHT: f32 = 34.0;
pub(super) const VIEWER_TOOLBAR_HEIGHT: f32 = 42.0;
pub(super) const TOP_CHROME_HEIGHT: f32 = TITLE_BAR_HEIGHT + VIEWER_TOOLBAR_HEIGHT;
pub(super) const RESIZE_BORDER: f64 = 7.0;

#[derive(Clone, Debug, Deserialize, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct ViewerTag {
    pub name: String,
    #[serde(default)]
    pub display_name: Option<String>,
    pub category: i64,
    pub confidence: Option<f64>,
    pub source: String,
}

#[derive(Clone, Debug, Deserialize, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct ViewerCollection {
    pub id: String,
    pub name: String,
}

#[derive(Clone, Debug, Deserialize, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct ViewerDominantColor {
    pub rgb: u32,
    pub weight: f64,
}

#[derive(Clone, Debug, Deserialize, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct ViewerImage {
    pub image_id: String,
    pub display_name: String,
    pub width: Option<u64>,
    pub height: Option<u64>,
    pub file_size: Option<u64>,
    pub created_at: Option<i64>,
    pub mime_type: Option<String>,
    pub modified_at: Option<i64>,
    pub imported_at: i64,
    pub availability: String,
    #[serde(default)]
    pub favorite: bool,
    #[serde(default)]
    pub rating: Option<i64>,
    pub preview_data_url: Option<String>,
    #[serde(default)]
    pub dominant_colors: Vec<ViewerDominantColor>,
    pub path: Option<PathBuf>,
    pub expected_file_size: Option<u64>,
    #[serde(default)]
    pub pixel_format: Option<String>,
    #[serde(default)]
    pub collections: Vec<ViewerCollection>,
    #[serde(default)]
    pub tags: Vec<ViewerTag>,
}

#[derive(Clone, Debug, Deserialize, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct ViewerResolvedImage {
    pub image_id: String,
    pub path: PathBuf,
    pub expected_file_size: u64,
    pub pixel_format: Option<String>,
    #[serde(default)]
    pub collections: Vec<ViewerCollection>,
    #[serde(default)]
    pub tags: Vec<ViewerTag>,
}

#[derive(Clone, Debug, Deserialize, Serialize)]
#[serde(tag = "command", rename_all = "camelCase")]
pub enum ViewerCommand {
    Open {
        images: Vec<ViewerImage>,
        active_image_id: String,
        theme: ViewerTheme,
        accent_palette: ViewerAccentPalette,
    },
    Resolve {
        image: ViewerResolvedImage,
    },
    ResolveFailed {
        image_id: String,
    },
    Preview {
        image_id: String,
        data_url: Option<String>,
    },
    Theme {
        theme: ViewerTheme,
        accent_palette: ViewerAccentPalette,
    },
    Close,
}

#[derive(Clone, Copy, Debug, Default, Deserialize, Serialize, PartialEq, Eq)]
#[serde(rename_all = "camelCase")]
pub enum ViewerTheme {
    Light,
    #[default]
    Dark,
}

#[derive(Clone, Copy, Debug, Default, Deserialize, Serialize, PartialEq, Eq)]
#[serde(rename_all = "camelCase")]
pub enum ViewerAccentPalette {
    #[default]
    Gold,
    Red,
    Pink,
    Blue,
    White,
    Green,
}

enum ViewerEvent {
    Command(ViewerCommand),
    Decoded {
        generation: u64,
        image_id: String,
        frame: gpu::Frame,
        animation: Vec<(gpu::Frame, std::time::Duration)>,
        upload_millis: u128,
        decode_millis: u128,
    },
    DecodeFailed {
        generation: u64,
        image_id: String,
        message: String,
    },
}

pub fn run(bounds: Option<StartupBounds>) -> Result<(), String> {
    let event_loop = EventLoop::<ViewerEvent>::with_user_event()
        .build()
        .map_err(|error| error.to_string())?;
    let proxy = event_loop.create_proxy();
    let reader_proxy = proxy.clone();
    thread::Builder::new()
        .name("tagger-native-viewer-control".into())
        .spawn(move || {
            for line in io::stdin().lock().lines() {
                let Ok(line) = line else {
                    break;
                };
                match serde_json::from_str::<ViewerCommand>(&line) {
                    Ok(command) => {
                        if reader_proxy
                            .send_event(ViewerEvent::Command(command))
                            .is_err()
                        {
                            break;
                        }
                    }
                    Err(error) => eprintln!("invalid native viewer command: {error}"),
                }
            }
            let _ = reader_proxy.send_event(ViewerEvent::Command(ViewerCommand::Close));
        })
        .map_err(|error| error.to_string())?;
    let mut app = ViewerApp::new(proxy, bounds);
    event_loop
        .run_app(&mut app)
        .map_err(|error| error.to_string())
}

fn constrained_offset(view: ViewUniform, candidate: [f32; 2]) -> [f32; 2] {
    let rotated = (view.rotation_quarters as i32).rem_euclid(2) != 0;
    let source = if rotated {
        [view.image_size[1], view.image_size[0]]
    } else {
        view.image_size
    };
    let fit = (view.viewport[0] * FIT_FRACTION / source[0])
        .min(view.viewport[1] * FIT_FRACTION / source[1])
        .min(1.0);
    let maximum_x = ((source[0] * fit * view.scale - view.viewport[0]) * 0.5).max(0.0);
    let maximum_y = ((source[1] * fit * view.scale - view.viewport[1]) * 0.5).max(0.0);
    [
        candidate[0].clamp(-maximum_x, maximum_x),
        candidate[1].clamp(-maximum_y, maximum_y),
    ]
}

fn actual_pixel_scale(view: ViewUniform) -> f32 {
    let rotated = (view.rotation_quarters as i32).rem_euclid(2) != 0;
    let source = if rotated {
        [view.image_size[1], view.image_size[0]]
    } else {
        view.image_size
    };
    if source[0] <= 0.0 || source[1] <= 0.0 || view.viewport[0] <= 0.0 || view.viewport[1] <= 0.0 {
        return 1.0;
    }
    let fit = (view.viewport[0] * FIT_FRACTION / source[0])
        .min(view.viewport[1] * FIT_FRACTION / source[1])
        .min(1.0);
    if fit <= f32::EPSILON {
        return 1.0;
    }
    (1.0 / fit).clamp(0.25, 16.0)
}

#[cfg(test)]
mod tests {
    use super::{
        apply_theme, constrained_offset, decode_image, detail_tag, draw_interface,
        resize_direction, rotation_path, viewer_palette, ViewUniform, ViewerAccentPalette,
        ViewerCollection, ViewerCommand, ViewerImage, ViewerTag, ViewerTheme, ViewerViewFlags,
    };
    use std::{path::PathBuf, time::Instant};
    use winit::{
        dpi::{PhysicalPosition, PhysicalSize},
        window::ResizeDirection,
    };

    fn view(
        viewport: [f32; 2],
        image_size: [f32; 2],
        scale: f32,
        rotation_quarters: f32,
    ) -> ViewUniform {
        ViewUniform {
            viewport,
            image_size,
            offset: [0.0; 2],
            scale,
            rotation_quarters,
            flip_x: 1.0,
            grayscale: 0.0,
        }
    }

    #[test]
    fn smaller_axes_are_locked_to_the_center() {
        assert_eq!(
            constrained_offset(
                view([1200.0, 800.0], [600.0, 400.0], 1.0, 0.0),
                [300.0, -200.0]
            ),
            [0.0, 0.0]
        );
    }

    #[test]
    fn overflowing_axes_keep_an_image_edge_at_the_viewport() {
        let constrained = constrained_offset(
            view([1000.0, 600.0], [2000.0, 1200.0], 2.0, 0.0),
            [5000.0, -5000.0],
        );
        assert_eq!(constrained, [420.0, -252.0]);
    }

    #[test]
    fn actual_pixel_scale_matches_inverse_fit_and_respects_rotation() {
        let large = view([1000.0, 1000.0], [2000.0, 1000.0], 1.0, 0.0);
        // fit = min(1000*0.92/2000, 1000*0.92/1000) = 0.46 -> 1/fit = 2.1739...
        assert!((super::actual_pixel_scale(large) - (2000.0 / 920.0)).abs() < 0.01);

        let small = view([1000.0, 1000.0], [400.0, 300.0], 1.0, 0.0);
        // fit = 1.0 (not upscaled) -> 1:1 scale is 1.0
        assert!((super::actual_pixel_scale(small) - 1.0).abs() < 0.001);

        let rotated = view([1000.0, 500.0], [1000.0, 400.0], 1.0, 1.0);
        // rotated source = [400, 1000], fit = 500*0.92/1000 = 0.46 -> 1/fit = 2.1739
        assert!((super::actual_pixel_scale(rotated) - (1000.0 / 460.0)).abs() < 0.01);
    }

    #[test]
    fn quarter_turn_swaps_axis_constraints() {
        let constrained = constrained_offset(
            view([1000.0, 600.0], [1200.0, 400.0], 2.0, 1.0),
            [5000.0, 5000.0],
        );
        assert_eq!(constrained[0], 0.0);
        assert!(constrained[1] > 0.0);
    }

    #[test]
    fn decorationless_window_edges_map_to_resize_directions() {
        use egui::CursorIcon::{ResizeHorizontal, ResizeNeSw, ResizeNwSe, ResizeVertical};
        use ResizeDirection::*;
        let size = PhysicalSize::new(1280, 800);
        for (x, y, direction, cursor) in [
            (2.0, 2.0, NorthWest, ResizeNwSe),
            (640.0, 2.0, North, ResizeVertical),
            (1278.0, 2.0, NorthEast, ResizeNeSw),
            (1278.0, 400.0, East, ResizeHorizontal),
            (1278.0, 798.0, SouthEast, ResizeNwSe),
            (640.0, 798.0, South, ResizeVertical),
            (2.0, 798.0, SouthWest, ResizeNeSw),
            (2.0, 400.0, West, ResizeHorizontal),
        ] {
            let hit = resize_direction(size, PhysicalPosition::new(x, y));
            assert_eq!(hit, Some(direction));
            assert_eq!(hit.map(super::ui::resize_cursor), Some(cursor));
        }
        assert_eq!(
            resize_direction(size, PhysicalPosition::new(640.0, 400.0)),
            None
        );
    }

    #[test]
    fn every_theme_keeps_primary_and_selection_roles_distinct() {
        let palettes = [
            ViewerAccentPalette::Gold,
            ViewerAccentPalette::Red,
            ViewerAccentPalette::Pink,
            ViewerAccentPalette::Blue,
            ViewerAccentPalette::White,
            ViewerAccentPalette::Green,
        ];
        for theme in [ViewerTheme::Light, ViewerTheme::Dark] {
            for accent_palette in palettes {
                let palette = viewer_palette(theme, accent_palette);
                assert_ne!(palette.accent, palette.selection);
                assert_ne!(palette.accent_surface, palette.selection_surface);
            }
        }
    }

    fn contrast_ratio(foreground: egui::Color32, background: egui::Color32) -> f64 {
        let luminance = |color: egui::Color32| {
            let linear = |value: u8| {
                let value = f64::from(value) / 255.0;
                if value <= 0.04045 {
                    value / 12.92
                } else {
                    ((value + 0.055) / 1.055).powf(2.4)
                }
            };
            0.2126 * linear(color.r()) + 0.7152 * linear(color.g()) + 0.0722 * linear(color.b())
        };
        let foreground = luminance(foreground);
        let background = luminance(background);
        (foreground.max(background) + 0.05) / (foreground.min(background) + 0.05)
    }

    #[test]
    fn application_theme_survives_opposite_system_theme_and_live_switches() {
        let context = egui::Context::default();
        for accent in [
            ViewerAccentPalette::Gold,
            ViewerAccentPalette::Red,
            ViewerAccentPalette::Pink,
            ViewerAccentPalette::Blue,
            ViewerAccentPalette::White,
            ViewerAccentPalette::Green,
        ] {
            for theme in [ViewerTheme::Dark, ViewerTheme::Light, ViewerTheme::Dark] {
                apply_theme(&context, theme, accent);
                let expected = if theme == ViewerTheme::Dark {
                    egui::Theme::Dark
                } else {
                    egui::Theme::Light
                };
                for system in [egui::Theme::Light, egui::Theme::Dark] {
                    let _ = context.run(
                        egui::RawInput {
                            system_theme: Some(system),
                            ..Default::default()
                        },
                        |context| {
                            assert_eq!(
                                context.theme(),
                                expected,
                                "OS theme must not replace the resolved app preference"
                            );
                            let palette = viewer_palette(theme, accent);
                            let style = context.style();
                            assert_eq!(
                                style.visuals.text_color(),
                                palette.text,
                                "details and tooltip text must use the app foreground"
                            );
                            assert_eq!(style.visuals.window_fill, palette.panel);
                        },
                    );
                }
            }
        }
    }

    #[test]
    fn viewer_text_and_control_states_meet_contrast_in_all_palettes() {
        let context = egui::Context::default();
        for theme in [ViewerTheme::Dark, ViewerTheme::Light] {
            for accent in [
                ViewerAccentPalette::Gold,
                ViewerAccentPalette::Red,
                ViewerAccentPalette::Pink,
                ViewerAccentPalette::Blue,
                ViewerAccentPalette::White,
                ViewerAccentPalette::Green,
            ] {
                apply_theme(&context, theme, accent);
                let palette = viewer_palette(theme, accent);
                let style = context.style();
                let visuals = &style.visuals;
                let check = |foreground, background| {
                    let contrast = contrast_ratio(foreground, background);
                    assert!(
                        contrast >= 4.5,
                        "text contrast {contrast:.2}: {foreground:?} on {background:?}"
                    );
                };
                for background in [
                    palette.header,
                    palette.panel,
                    palette.surface,
                    palette.surface_hover,
                    palette.accent_surface,
                    palette.selection_surface,
                    palette.role_tag,
                    palette.rating_tag,
                    palette.regular_tag,
                ] {
                    check(visuals.text_color(), background);
                }
                for background in [palette.header, palette.panel, palette.surface] {
                    check(palette.muted_text, background);
                }
                check(visuals.error_fg_color, palette.panel);
                check(visuals.selection.stroke.color, visuals.selection.bg_fill);
                for widget in [
                    visuals.widgets.noninteractive,
                    visuals.widgets.inactive,
                    visuals.widgets.hovered,
                    visuals.widgets.active,
                    visuals.widgets.open,
                ] {
                    check(widget.fg_stroke.color, widget.bg_fill);
                    check(widget.fg_stroke.color, widget.weak_bg_fill);
                }
            }
        }
    }

    #[test]
    fn rotation_paths_match_action_semantics() {
        let clockwise = rotation_path(egui::Pos2::ZERO, true);
        let reverse = rotation_path(egui::Pos2::ZERO, false);
        for (right, left) in clockwise.iter().zip(&reverse) {
            assert_eq!(right.x, -left.x);
            assert_eq!(right.y, left.y);
        }
        for pair in clockwise.windows(2) {
            assert!(pair[0].x * pair[1].y - pair[0].y * pair[1].x > 0.);
        }
        assert!(clockwise.last().unwrap().x > 6.0);
    }

    #[test]
    fn detail_tag_text_can_be_drag_selected_and_copied_without_shortening() {
        let context = egui::Context::default();
        let tag = ViewerTag {
            name: "a_very_long_complete_tag_name_that_must_remain_copyable".into(),
            display_name: None,
            category: 4,
            confidence: Some(0.9),
            source: "manual".into(),
        };
        let mut time = 10.0;
        let mut frame = |events: Vec<egui::Event>| {
            time += 1.0 / 60.0;
            let mut rect = egui::Rect::NOTHING;
            let output = context.run(
                egui::RawInput {
                    screen_rect: Some(egui::Rect::from_min_size(
                        egui::Pos2::ZERO,
                        egui::vec2(340.0, 400.0),
                    )),
                    time: Some(time),
                    events,
                    ..Default::default()
                },
                |context| {
                    egui::CentralPanel::default().show(context, |ui| {
                        ui.horizontal_wrapped(|ui| {
                            let response = detail_tag(
                                ui,
                                viewer_palette(ViewerTheme::Dark, ViewerAccentPalette::Gold),
                                &tag,
                                320.0,
                            );
                            rect = response.rect;
                        });
                    });
                },
            );
            (output, rect)
        };
        let (_, rect) = frame(vec![]);
        assert!(rect.width() <= 306.0);
        assert!(rect.height() > 14.0, "long tags wrap within the sidebar");
        let start = rect.left_top() + egui::vec2(1.0, 7.0);
        let end = rect.right_bottom() - egui::vec2(0.1, 1.0);
        frame(vec![egui::Event::PointerMoved(egui::pos2(330.0, 390.0))]);
        // Initialize egui's pointer history before moving onto the text, so
        // tooltip timing follows an ordinary mouse entering the sidebar.
        for _ in 0..10 {
            frame(vec![]);
        }
        frame(vec![egui::Event::PointerMoved(start)]);
        frame(vec![egui::Event::PointerButton {
            pos: start,
            button: egui::PointerButton::Primary,
            pressed: true,
            modifiers: egui::Modifiers::NONE,
        }]);
        frame(vec![egui::Event::PointerMoved(end)]);
        frame(vec![egui::Event::PointerButton {
            pos: end,
            button: egui::PointerButton::Primary,
            pressed: false,
            modifiers: egui::Modifiers::NONE,
        }]);
        let (output, _) = frame(vec![egui::Event::Copy]);
        assert!(
            output.platform_output.commands.iter().any(
                |command| matches!(command, egui::OutputCommand::CopyText(text) if text == &tag.name)
            ),
            "dragging a detail tag must copy its full unmodified name: {:?}",
            output.platform_output.commands
        );
        assert!(egui::text_selection::LabelSelectionState::load(&context).has_selection());
        frame(vec![egui::Event::Key {
            key: egui::Key::Escape,
            physical_key: None,
            pressed: true,
            repeat: false,
            modifiers: egui::Modifiers::NONE,
        }]);
        assert!(
            !egui::text_selection::LabelSelectionState::load(&context).has_selection(),
            "Escape clears label selection before viewer shortcuts become active again"
        );
    }

    #[test]
    fn details_wheel_scrolls_over_tags_and_requests_followup_frames() {
        let context = egui::Context::default();
        let image: ViewerImage = serde_json::from_value(serde_json::json!({
            "imageId": "scroll-fixture",
            "displayName": "sample.jpg",
            "width": 1920,
            "height": 1080,
            "fileSize": 42,
            "importedAt": 1_786_032_000_000_i64,
            "availability": "available",
            "path": "C:/Pictures/sample.jpg",
            "tags": (0..80).map(|index| serde_json::json!({
                "name": format!("wheel_tag_{index:02}"),
                "category": 0,
                "source": "manual"
            })).collect::<Vec<_>>()
        }))
        .expect("viewer scroll fixture deserializes");
        let mut time = 10.0;
        let mut frame = |events: Vec<egui::Event>| {
            time += 1.0 / 60.0;
            context.run(
                egui::RawInput {
                    screen_rect: Some(egui::Rect::from_min_size(
                        egui::Pos2::ZERO,
                        egui::vec2(1280.0, 800.0),
                    )),
                    time: Some(time),
                    events,
                    ..Default::default()
                },
                |context| {
                    draw_interface(
                        context,
                        Some(&image),
                        0,
                        1,
                        1.0,
                        true,
                        false,
                        None,
                        ViewerTheme::Dark,
                        ViewerAccentPalette::Gold,
                        1.0,
                        None,
                        ViewerViewFlags::default(),
                    );
                },
            )
        };
        let tag_position = |output: &egui::FullOutput| {
            output.shapes.iter().find_map(|shape| match &shape.shape {
                egui::Shape::Text(text) if text.galley.text() == "wheel_tag_00" => Some(text.pos),
                _ => None,
            })
        };
        frame(vec![egui::Event::PointerMoved(egui::pos2(100.0, 400.0))]);
        for _ in 0..10 {
            frame(vec![]);
        }
        let initial = frame(vec![]);
        let before = tag_position(&initial).expect("first tag is visible before scrolling");
        let tag_rects: Vec<_> = initial
            .shapes
            .iter()
            .filter_map(|shape| match &shape.shape {
                egui::Shape::Text(text) if text.galley.text().starts_with("wheel_tag") => {
                    Some(egui::Rect::from_min_size(text.pos, text.galley.size()))
                }
                _ => None,
            })
            .collect();
        assert!(tag_rects.len() > 20, "tags wrap into multiple visible rows");
        assert!(tag_rects.iter().all(|rect| rect.right() <= 1269.0));
        frame(vec![egui::Event::PointerMoved(
            before + egui::vec2(8.0, 6.0),
        )]);
        let wheel = frame(vec![egui::Event::MouseWheel {
            unit: egui::MouseWheelUnit::Line,
            delta: egui::vec2(0.0, -1.0),
            modifiers: egui::Modifiers::NONE,
        }]);
        assert!(
            wheel.viewport_output[&egui::ViewportId::ROOT]
                .repaint_delay
                .is_zero(),
            "smoothed wheel input must repaint even without another mouse event"
        );
        let mut after = before;
        for _ in 0..30 {
            after = tag_position(&frame(vec![])).expect("small scroll keeps the first tag visible");
        }
        assert!(
            before.y - after.y > 20.0,
            "wheel input over selectable tags must move the sidebar: {before:?} -> {after:?}"
        );
    }

    #[test]
    fn control_protocol_keeps_the_active_identity() {
        let command = ViewerCommand::Open {
            images: vec![ViewerImage {
                image_id: "019fa6ee-1e58-74f1-b38b-3c021225c4af".into(),
                display_name: "sample.jpg".into(),
                width: Some(1920),
                height: Some(1080),
                file_size: Some(42),
                created_at: None,
                mime_type: Some("image/jpeg".into()),
                modified_at: None,
                imported_at: 1_786_032_000_000,
                availability: "available".into(),
                favorite: true,
                rating: Some(4),
                preview_data_url: None,
                dominant_colors: vec![],
                path: Some(PathBuf::from("/tmp/sample.jpg")),
                expected_file_size: Some(42),
                pixel_format: Some("RGB24".into()),
                collections: vec![ViewerCollection {
                    id: "019fa6ee-1e58-74f1-b38b-3c021225c4b0".into(),
                    name: "Sample Collection".into(),
                }],
                tags: vec![],
            }],
            active_image_id: "019fa6ee-1e58-74f1-b38b-3c021225c4af".into(),
            theme: ViewerTheme::Dark,
            accent_palette: ViewerAccentPalette::Pink,
        };
        let encoded = serde_json::to_string(&command).expect("viewer command serializes");
        let decoded: ViewerCommand =
            serde_json::from_str(&encoded).expect("viewer command round trips");
        match decoded {
            ViewerCommand::Open {
                active_image_id,
                images,
                theme,
                accent_palette,
            } => {
                assert_eq!(active_image_id, "019fa6ee-1e58-74f1-b38b-3c021225c4af");
                assert_eq!(images.len(), 1);
                assert_eq!(images[0].pixel_format.as_deref(), Some("RGB24"));
                assert_eq!(images[0].collections.len(), 1);
                assert_eq!(theme, ViewerTheme::Dark);
                assert_eq!(accent_palette, ViewerAccentPalette::Pink);
            }
            _ => {
                panic!("open command changed variant")
            }
        }
    }

    #[test]
    fn wgsl_shader_has_valid_struct_syntax() {
        assert!(
            !super::gpu::SHADER.contains("pub("),
            "WGSL shader must not contain Rust visibility qualifiers"
        );
        assert!(super::gpu::SHADER.contains("struct ViewUniform"));
        assert!(super::gpu::SHADER.contains("flip_x: f32"));
        assert!(super::gpu::SHADER.contains("grayscale: f32"));
        assert!(super::gpu::SHADER.contains("struct TileUniform"));
        assert!(super::gpu::SHADER.contains("fn vertex_main"));
        assert!(super::gpu::SHADER.contains("fn fragment_main"));
        assert_eq!(std::mem::size_of::<ViewUniform>(), 40);
    }

    #[test]
    fn preview_and_resolution_failure_preserve_page_identity() {
        for command in [
            ViewerCommand::Preview {
                image_id: "next".into(),
                data_url: Some("data:image/png;base64,AA==".into()),
            },
            ViewerCommand::ResolveFailed {
                image_id: "next".into(),
            },
        ] {
            let encoded = serde_json::to_value(command).unwrap();
            let decoded: ViewerCommand = serde_json::from_value(encoded.clone()).unwrap();
            assert_eq!(serde_json::to_value(decoded).unwrap(), encoded);
        }
    }

    #[test]
    fn optional_native_decode_benchmark() {
        let Ok(path) = std::env::var("TAGGER_NATIVE_VIEWER_BENCHMARK") else {
            return;
        };
        let started = Instant::now();
        let image = decode_image(&PathBuf::from(&path)).expect("benchmark image decodes");
        let decoded = started.elapsed();
        let started_rgba = Instant::now();
        let rgba = image.into_rgba8();
        eprintln!(
            "native viewer benchmark: path={} dimensions={}x{} decode_ms={} rgba_ms={} rgba_bytes={}",
            path,
            rgba.width(),
            rgba.height(),
            decoded.as_millis(),
            started_rgba.elapsed().as_millis(),
            rgba.len()
        );
    }
}
