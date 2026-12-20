use super::text as tr;
use super::theme::viewer_palette;
use super::widgets::{
    availability_text, detail_metric, detail_row, detail_tag, format_bytes, format_timestamp,
    viewer_icon_button, ViewerIcon,
};
use super::{
    ViewerAccentPalette, ViewerImage, ViewerTheme, RESIZE_BORDER, SIDEBAR_WIDTH, TITLE_BAR_HEIGHT,
    TOP_CHROME_HEIGHT,
};
use winit::{
    dpi::{PhysicalPosition, PhysicalSize},
    window::ResizeDirection,
};

#[derive(Clone, Copy, Default)]
pub(super) struct ViewerViewFlags {
    pub(super) flip_x: bool,
    pub(super) grayscale: bool,
    pub(super) always_on_top: bool,
    pub(super) animated: bool,
    pub(super) animation_paused: bool,
    pub(super) animation_frame_index: usize,
    pub(super) animation_frame_count: usize,
    pub(super) actual_pixel_scale: f32,
}

#[derive(Default)]
pub(super) struct InterfaceActions {
    pub(super) close: bool,
    pub(super) minimize: bool,
    pub(super) maximize: bool,
    pub(super) drag_window: bool,
    pub(super) previous: bool,
    pub(super) next: bool,
    pub(super) zoom_in: bool,
    pub(super) zoom_out: bool,
    pub(super) set_scale: Option<f32>,
    pub(super) zoom_actual_pixels: bool,
    pub(super) toggle_animation_play: bool,
    pub(super) reset: bool,
    pub(super) rotate_counterclockwise: bool,
    pub(super) rotate_clockwise: bool,
    pub(super) toggle_flip_x: bool,
    pub(super) toggle_grayscale: bool,
    pub(super) toggle_always_on_top: bool,
    pub(super) toggle_favorite: bool,
    pub(super) set_rating: Option<Option<i64>>,
    pub(super) toggle_info: bool,
    pub(super) context_action: Option<ContextAction>,
    pub(super) close_context_menu: bool,
}

#[derive(Clone)]
pub(super) enum ContextAction {
    CopyName,
    CopyPath,
    Reveal,
    OpenWith,
    ToggleFlipX,
    ToggleGrayscale,
    ToggleAlwaysOnTop,
    ToggleFavorite,
    OpenCollection(String),
}

pub(super) fn resize_direction(
    size: PhysicalSize<u32>,
    cursor: PhysicalPosition<f64>,
) -> Option<ResizeDirection> {
    let left = cursor.x <= RESIZE_BORDER;
    let right = cursor.x >= size.width as f64 - RESIZE_BORDER;
    let top = cursor.y <= RESIZE_BORDER;
    let bottom = cursor.y >= size.height as f64 - RESIZE_BORDER;
    match (left, right, top, bottom) {
        (true, _, true, _) => Some(ResizeDirection::NorthWest),
        (_, true, true, _) => Some(ResizeDirection::NorthEast),
        (true, _, _, true) => Some(ResizeDirection::SouthWest),
        (_, true, _, true) => Some(ResizeDirection::SouthEast),
        (true, _, _, _) => Some(ResizeDirection::West),
        (_, true, _, _) => Some(ResizeDirection::East),
        (_, _, true, _) => Some(ResizeDirection::North),
        (_, _, _, true) => Some(ResizeDirection::South),
        _ => None,
    }
}

pub(super) fn resize_cursor(direction: ResizeDirection) -> egui::CursorIcon {
    use ResizeDirection::*;
    match direction {
        East | West => egui::CursorIcon::ResizeHorizontal,
        North | South => egui::CursorIcon::ResizeVertical,
        NorthWest | SouthEast => egui::CursorIcon::ResizeNwSe,
        NorthEast | SouthWest => egui::CursorIcon::ResizeNeSw,
    }
}

pub(super) fn window_title_job(
    ui: &egui::Ui,
    title: &str,
    width: f32,
    color: egui::Color32,
) -> egui::text::LayoutJob {
    const TITLE_FONT_SIZE: f32 = 13.0;
    // Unlike the multiline widgets, simple_singleline looks up a glyph for LF.
    let title = if title.contains('\n') {
        std::borrow::Cow::Owned(title.replace('\n', " "))
    } else {
        std::borrow::Cow::Borrowed(title)
    };
    let safe_title = super::fonts::sanitize_ui_text(ui, &title, TITLE_FONT_SIZE);
    let mut job = egui::text::LayoutJob::simple_singleline(
        safe_title.into_owned(),
        egui::FontId::proportional(TITLE_FONT_SIZE),
        color,
    );
    job.wrap.max_width = (width - 12.0).max(1.0);
    job.wrap.max_rows = 1;
    job.wrap.break_anywhere = true;
    if !super::fonts::is_char_safe_in_ui(ui, '…', TITLE_FONT_SIZE) {
        job.wrap.overflow_character = None;
    }
    job
}

pub(super) fn draw_interface(
    context: &egui::Context,
    image: Option<&ViewerImage>,
    index: usize,
    total: usize,
    scale: f32,
    info_visible: bool,
    maximized: bool,
    load_error: Option<&str>,
    theme: ViewerTheme,
    accent_palette: ViewerAccentPalette,
    info_fraction: f32,
    context_menu_position: Option<egui::Pos2>,
    view_flags: ViewerViewFlags,
) -> InterfaceActions {
    let mut actions = InterfaceActions::default();
    let palette = viewer_palette(theme, accent_palette);
    egui::TopBottomPanel::top("native-viewer-header")
        .exact_height(TOP_CHROME_HEIGHT)
        .frame(egui::Frame::new().fill(palette.header))
        .show(context, |ui| {
            let (header, _) = ui.allocate_exact_size(
                egui::vec2(ui.available_width(), TOP_CHROME_HEIGHT),
                egui::Sense::hover(),
            );
            let mut title = header.shrink2(egui::vec2(8.0, 0.0));
            title.set_height(TITLE_BAR_HEIGHT);
            let mut toolbar = header;
            toolbar.min.y = title.bottom();
            ui.painter().rect_filled(toolbar, 0, palette.panel);
            for y in [toolbar.top(), toolbar.bottom() - 0.5] {
                ui.painter().hline(
                    toolbar.x_range(),
                    y,
                    egui::Stroke::new(1.0_f32, palette.border),
                );
            }
            let row = |rect| {
                egui::UiBuilder::new()
                    .max_rect(rect)
                    .layout(egui::Layout::left_to_right(egui::Align::Center))
            };
            let mut bar = ui.new_child(row(title));
            bar.spacing_mut().item_spacing.x = 0.0;
            let name = image.map_or("ALICE", |image| &image.display_name);
            let safe_title_hover = super::fonts::sanitize_body_text(&bar, name).into_owned();
            let (rect, response) = bar.allocate_exact_size(
                egui::vec2((title.width() - 3.0 * 36.0).max(0.), TITLE_BAR_HEIGHT),
                egui::Sense::click_and_drag(),
            );
            let job = window_title_job(&bar, name, rect.width(), palette.text);
            let text = bar.fonts(|fonts| fonts.layout_job(job));
            let elided = text.elided;
            bar.painter().with_clip_rect(rect).galley(
                egui::pos2(rect.left() + 4., rect.center().y - text.size().y * 0.5),
                text,
                palette.text,
            );
            actions.drag_window = response.drag_started();
            actions.maximize = response.double_clicked();
            if elided {
                response.on_hover_text(safe_title_hover);
            }
            let title_button = |bar: &mut egui::Ui, icon, tip: &str| {
                let safe_tip = super::fonts::sanitize_body_text(bar, tip).into_owned();
                viewer_icon_button(bar, egui::vec2(36.0, 26.0), icon, palette)
                    .on_hover_text(safe_tip)
                    .clicked()
            };
            actions.minimize =
                title_button(&mut bar, ViewerIcon::Minimize, tr("最小化", "Minimize"));
            actions.maximize |= title_button(
                &mut bar,
                ViewerIcon::Maximize(maximized),
                if maximized {
                    tr("还原", "Restore")
                } else {
                    tr("最大化", "Maximize")
                },
            );
            actions.close = title_button(&mut bar, ViewerIcon::Close, tr("关闭", "Close"));

            let button = |ui: &mut egui::Ui, icon, tip: &str| {
                let safe_tip = super::fonts::sanitize_body_text(ui, tip).into_owned();
                viewer_icon_button(ui, egui::vec2(30., 30.), icon, palette)
                    .on_hover_text(safe_tip)
                    .clicked()
            };
            let inner = toolbar.shrink2(egui::vec2(10., 5.));
            let mut left = ui.new_child(row(inner));
            left.spacing_mut().item_spacing.x = 3.;
            actions.previous = left
                .add_enabled_ui(index > 0, |ui| {
                    button(ui, ViewerIcon::Previous, tr("上一张", "Previous image"))
                })
                .inner;
            actions.next = left
                .add_enabled_ui(total > 0, |ui| {
                    button(ui, ViewerIcon::Next, tr("下一张", "Next image"))
                })
                .inner;
            if total > 0 && inner.width() >= 540. {
                left.add_space(5.);
                let page_text = format!("{} / {total}", index + 1);
                let safe_page = super::fonts::sanitize_ui_text(&left, &page_text, 12.0);
                left.label(
                    egui::RichText::new(safe_page.as_ref())
                        .size(12.)
                        .color(palette.muted_text),
                );
            }
            if view_flags.animated && view_flags.animation_frame_count > 1 && inner.width() >= 640.
            {
                left.add_space(6.);
                let label = format!(
                    "{} {}/{}",
                    if view_flags.animation_paused {
                        "▶"
                    } else {
                        "⏸"
                    },
                    view_flags.animation_frame_index + 1,
                    view_flags.animation_frame_count,
                );
                let anim_label = super::fonts::sanitize_ui_text(&left, &label, 11.5).into_owned();
                let anim_tip = super::fonts::sanitize_body_text(
                    &left,
                    tr(
                        "暂停或继续动画 (Space)，暂停时 [ / ] 逐帧步进",
                        "Pause/resume animation (Space); use [ / ] to step frames when paused",
                    ),
                )
                .into_owned();
                if left
                    .add(
                        egui::Button::new(egui::RichText::new(anim_label).size(11.5))
                            .fill(palette.surface_hover)
                            .corner_radius(6),
                    )
                    .on_hover_text(anim_tip)
                    .clicked()
                {
                    actions.toggle_animation_play = true;
                }
            }

            // Keep the zoom controls centered even when the page count changes.
            let zoom = egui::Rect::from_center_size(inner.center(), egui::vec2(204., 32.));
            let mut center = ui.new_child(row(zoom));
            center.spacing_mut().item_spacing.x = 4.;
            actions.zoom_out = button(&mut center, ViewerIcon::ZoomOut, tr("缩小", "Zoom out"));
            let fitted = (scale - 1.0).abs() < 0.001;
            let is_actual_pixels = view_flags.actual_pixel_scale > 0.0
                && (scale - view_flags.actual_pixel_scale).abs() < 0.015
                && !fitted;
            center.spacing_mut().combo_width = 96.;
            let raw_selected_zoom = if fitted {
                tr("适合窗口", "Fit").to_string()
            } else if is_actual_pixels {
                "1:1".to_string()
            } else {
                format!("{scale:.2}×")
            };
            let safe_selected_zoom =
                super::fonts::sanitize_body_text(&center, &raw_selected_zoom).into_owned();
            let safe_zoom_tip = super::fonts::sanitize_body_text(
                &center,
                tr(
                    "相对适合窗口的缩放倍数（按 A 切换 1:1 原始像素）",
                    "Zoom relative to fit (press A to toggle 1:1 actual pixels)",
                ),
            )
            .into_owned();
            egui::ComboBox::from_id_salt("native-viewer-scale-preset")
                .width(96.)
                .selected_text(safe_selected_zoom)
                .show_ui(&mut center, |ui| {
                    for (label, preset) in [
                        ("0.5×", 0.5),
                        (tr("适合窗口", "Fit"), 1.),
                        ("2×", 2.),
                        ("4×", 4.),
                    ] {
                        let safe_preset = super::fonts::sanitize_body_text(ui, label).into_owned();
                        if ui
                            .selectable_label((scale - preset).abs() < 0.001, safe_preset)
                            .clicked()
                        {
                            actions.set_scale = Some(preset);
                        }
                    }
                    ui.separator();
                    let safe_actual = super::fonts::sanitize_body_text(
                        ui,
                        tr("原始像素 1:1 (A)", "Actual 1:1 (A)"),
                    )
                    .into_owned();
                    if ui.selectable_label(is_actual_pixels, safe_actual).clicked() {
                        actions.zoom_actual_pixels = true;
                    }
                })
                .response
                .on_hover_text(safe_zoom_tip);
            actions.zoom_in = button(&mut center, ViewerIcon::ZoomIn, tr("放大", "Zoom in"));
            actions.reset = button(
                &mut center,
                ViewerIcon::Fit,
                tr("重置缩放和旋转", "Reset zoom and rotation"),
            );

            let mut right = ui.new_child(
                egui::UiBuilder::new()
                    .max_rect(inner)
                    .layout(egui::Layout::right_to_left(egui::Align::Center)),
            );
            right.spacing_mut().item_spacing.x = 4.;
            actions.toggle_info = button(
                &mut right,
                ViewerIcon::Info(info_visible),
                if info_visible {
                    tr("收起详情", "Hide details")
                } else {
                    tr("展开详情", "Show details")
                },
            );
            right.separator();
            actions.rotate_clockwise = button(
                &mut right,
                ViewerIcon::RotateClockwise,
                tr("顺时针旋转 90° (E)", "Rotate clockwise 90° (E)"),
            );
            actions.rotate_counterclockwise = button(
                &mut right,
                ViewerIcon::RotateCounterclockwise,
                tr("逆时针旋转 90° (R)", "Rotate counterclockwise 90° (R)"),
            );
        });

    if info_fraction > 0.01 {
        egui::SidePanel::right("native-viewer-details")
            .exact_width(SIDEBAR_WIDTH * info_fraction)
            .resizable(false)
            .frame(
                egui::Frame::new()
                    .fill(palette.header)
                    .stroke(egui::Stroke::new(1.0_f32, palette.border))
                    .inner_margin(egui::Margin::same(10)),
            )
            .show(context, |ui| {
                if info_fraction < 0.96 {
                    return;
                }
                ui.style_mut().interaction.selectable_labels = true;
                ui.set_max_width(SIDEBAR_WIDTH - 22.0);
                if let Some(image) = image {
                    ui.horizontal(|ui| {
                        let details_heading =
                            super::fonts::sanitize_ui_text(ui, tr("图片详情", "Image details"), 14.0);
                        ui.label(
                            egui::RichText::new(details_heading.as_ref())
                                .size(14.)
                                .strong(),
                        );
                        ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                            egui::Frame::new()
                                .fill(if image.availability == "available" {
                                    palette.accent_surface
                                } else {
                                    palette.danger_hover
                                })
                                .inner_margin(egui::Margin::symmetric(8, 3))
                                .corner_radius(8)
                                .show(ui, |ui| {
                                    let avail_label = super::fonts::sanitize_ui_text(
                                        ui,
                                        availability_text(&image.availability),
                                        12.0,
                                    );
                                    ui.label(
                                        egui::RichText::new(avail_label.as_ref())
                                            .size(12.)
                                            .color(palette.text),
                                    );
                                });
                        });
                    });
                    ui.add_space(6.0);
                }
                egui::ScrollArea::vertical()
                    .id_salt("native-viewer-details-scroll")
                    .auto_shrink([false, false])
                    // Mouse drags select text; wheel/trackpad and the
                    // scrollbar remain the scrolling controls.
                    .drag_to_scroll(false)
                    .show(ui, |ui| {
                        if let Some(image) = image {
                            let safe_display_name = super::fonts::sanitize_ui_text(
                                ui,
                                &image.display_name,
                                14.0,
                            );
                            ui.add(
                                egui::Label::new(
                                    egui::RichText::new(safe_display_name.as_ref())
                                        .size(14.0)
                                        .strong(),
                                )
                                .selectable(true)
                                .wrap(),
                            );
                            ui.add_space(8.0);
                            egui::Frame::new()
                                .fill(palette.surface)
                                .stroke(egui::Stroke::new(1.0_f32, palette.border))
                                .corner_radius(9)
                                .inner_margin(egui::Margin::symmetric(8, 7))
                                .show(ui, |ui| {
                                    ui.horizontal(|ui| {
                                        ui.spacing_mut().item_spacing.x = 4.0;
                                        let fav_label = super::fonts::sanitize_ui_text(
                                            ui,
                                            if image.favorite {
                                                tr("♥ 已收藏", "♥ Fav")
                                            } else {
                                                tr("♡ 收藏", "♡ Fav")
                                            },
                                            11.5,
                                        )
                                        .into_owned();
                                        let fav_tip = super::fonts::sanitize_body_text(
                                            ui,
                                            tr("切换收藏状态 (F)", "Toggle favorite (F)"),
                                        )
                                        .into_owned();
                                        let fav_btn = egui::Button::new(
                                            egui::RichText::new(fav_label)
                                                .size(11.5)
                                                .color(if image.favorite {
                                                    palette.accent
                                                } else {
                                                    palette.text
                                                }),
                                        )
                                        .fill(if image.favorite {
                                            palette.accent_surface
                                        } else {
                                            egui::Color32::TRANSPARENT
                                        })
                                        .stroke(egui::Stroke::new(1.0_f32, palette.border));
                                        if ui
                                            .add(fav_btn)
                                            .on_hover_text(fav_tip)
                                            .clicked()
                                        {
                                            actions.toggle_favorite = true;
                                        }
                                        ui.separator();
                                        let current_rating = image.rating.unwrap_or(0);
                                        for star in 1..=5_i64 {
                                            let filled = star <= current_rating;
                                            let star_label = super::fonts::sanitize_ui_text(
                                                ui,
                                                if filled { "★" } else { "☆" },
                                                12.5,
                                            )
                                            .into_owned();
                                            let star_tip = super::fonts::sanitize_body_text(
                                                ui,
                                                &format!("{} {star} ({star})", tr("评分", "Rate")),
                                            )
                                            .into_owned();
                                            let star_btn = egui::Button::new(
                                                egui::RichText::new(star_label)
                                                    .size(12.5)
                                                    .color(if filled {
                                                        palette.accent
                                                    } else {
                                                        palette.muted_text
                                                    }),
                                            )
                                            .frame(false)
                                            .min_size(egui::vec2(20.0, 22.0));
                                            if ui
                                                .add(star_btn)
                                                .on_hover_text(star_tip)
                                                .clicked()
                                            {
                                                actions.set_rating = Some(if image.rating == Some(star) {
                                                    None
                                                } else {
                                                    Some(star)
                                                });
                                            }
                                        }
                                    });
                                    ui.add_space(5.0);
                                    ui.horizontal(|ui| {
                                        ui.spacing_mut().item_spacing.x = 4.0;
                                        let pill = |ui: &mut egui::Ui, label: &str, active: bool, tip: &str| {
                                            let safe_label =
                                                super::fonts::sanitize_ui_text(ui, label, 11.0)
                                                    .into_owned();
                                            let safe_tip =
                                                super::fonts::sanitize_body_text(ui, tip)
                                                    .into_owned();
                                            let btn = egui::Button::new(
                                                egui::RichText::new(safe_label).size(11.0).color(
                                                    if active {
                                                        palette.accent
                                                    } else {
                                                        palette.text
                                                    },
                                                ),
                                            )
                                            .fill(if active {
                                                palette.accent_surface
                                            } else {
                                                egui::Color32::TRANSPARENT
                                            })
                                            .stroke(egui::Stroke::new(1.0_f32, palette.border));
                                            ui.add(btn).on_hover_text(safe_tip).clicked()
                                        };
                                        if pill(
                                            ui,
                                            tr("镜像 (H)", "Flip (H)"),
                                            view_flags.flip_x,
                                            tr("水平翻转画面 (H)", "Flip canvas horizontally (H)"),
                                        ) {
                                            actions.toggle_flip_x = true;
                                        }
                                        if pill(
                                            ui,
                                            tr("灰度 (G)", "Gray (G)"),
                                            view_flags.grayscale,
                                            tr("切换明度灰度检视 (G)", "Toggle luminance grayscale check (G)"),
                                        ) {
                                            actions.toggle_grayscale = true;
                                        }
                                        if pill(
                                            ui,
                                            tr("置顶 (P)", "Pin (P)"),
                                            view_flags.always_on_top,
                                            tr("窗口置顶，便于临摹参考 (P)", "Keep viewer always on top (P)"),
                                        ) {
                                            actions.toggle_always_on_top = true;
                                        }
                                    });
                                });
                            ui.add_space(8.0);
                            egui::Frame::new()
                                .fill(palette.surface)
                                .stroke(egui::Stroke::new(1.0_f32, palette.border))
                                .corner_radius(9)
                                .inner_margin(egui::Margin::same(10))
                                .show(ui, |ui| {
                                    ui.columns(2, |columns| {
                                        detail_metric(
                                            &mut columns[0],
                                            palette,
                                            tr("尺寸", "Dimensions"),
                                            match (image.width, image.height) {
                                                (Some(width), Some(height)) => {
                                                    format!("{width} × {height}")
                                                }
                                                _ => "-".into(),
                                            },
                                        );
                                        detail_metric(
                                            &mut columns[1],
                                            palette,
                                            tr("文件大小", "File size"),
                                            format_bytes(image.file_size),
                                        );
                                    });
                                    ui.add_space(3.0);
                                    ui.columns(2, |columns| {
                                        detail_metric(
                                            &mut columns[0],
                                            palette,
                                            tr("容器格式", "Format"),
                                            image.mime_type.clone().unwrap_or_else(|| "-".into()),
                                        );
                                        detail_metric(
                                            &mut columns[1],
                                            palette,
                                            tr("像素格式", "Pixel format"),
                                            image.pixel_format.clone().unwrap_or_else(|| {
                                                tr("正在解析…", "Loading…").into()
                                            }),
                                        );
                                    });
                                    if !image.dominant_colors.is_empty() {
                                        ui.add_space(8.0);
                                        let dominant_heading = super::fonts::sanitize_ui_text(
                                            ui,
                                            tr("主导色", "Dominant colors"),
                                            11.0,
                                        );
                                        ui.label(
                                            egui::RichText::new(dominant_heading.as_ref())
                                                .size(11.0)
                                                .color(palette.muted_text),
                                        );
                                        let total_weight: f64 = image
                                            .dominant_colors
                                            .iter()
                                            .map(|color| color.weight.max(0.0))
                                            .sum();
                                        ui.horizontal(|ui| {
                                            ui.spacing_mut().item_spacing.x = 0.0;
                                            let segment_width = ui.available_width();
                                            for color in image.dominant_colors.iter().take(6) {
                                                let ratio = if total_weight > 0.0 {
                                                    color.weight / total_weight
                                                } else {
                                                    1.0 / image.dominant_colors.len() as f64
                                                };
                                                let width = segment_width * ratio as f32;
                                                let hex = format!("#{:06X}", color.rgb & 0xFFFFFF);
                                                let (rect, response) = ui.allocate_exact_size(
                                                    egui::vec2(width, 18.0),
                                                    egui::Sense::hover(),
                                                );
                                                ui.painter().rect_filled(
                                                    rect,
                                                    2.0,
                                                    egui::Color32::from_rgb(
                                                        ((color.rgb >> 16) & 0xff) as u8,
                                                        ((color.rgb >> 8) & 0xff) as u8,
                                                        (color.rgb & 0xff) as u8,
                                                    ),
                                                );
                                                let swatch_tip = super::fonts::sanitize_body_text(
                                                    ui,
                                                    &format!(
                                                        "{} ({:.0}%)",
                                                        hex,
                                                        color.weight * 100.0
                                                    ),
                                                )
                                                .into_owned();
                                                response.on_hover_text(swatch_tip);
                                            }
                                        });
                                        ui.horizontal_wrapped(|ui| {
                                            for color in image.dominant_colors.iter().take(6) {
                                                let hex = format!("#{:06X}", color.rgb & 0xFFFFFF);
                                                let raw_swatch = format!(
                                                    "{} {:.0}%",
                                                    hex,
                                                    color.weight * 100.0
                                                );
                                                let safe_swatch = super::fonts::sanitize_ui_text(
                                                    ui,
                                                    &raw_swatch,
                                                    11.0,
                                                );
                                                ui.label(
                                                    egui::RichText::new(safe_swatch.as_ref())
                                                        .size(11.0)
                                                        .color(palette.muted_text),
                                                );
                                            }
                                        });
                                    }
                                    ui.add_space(5.0);
                                    ui.separator();
                                    ui.add_space(6.0);
                                    egui::Grid::new("native-viewer-detail-grid")
                                        .num_columns(2)
                                        .spacing(egui::vec2(13.0, 7.0))
                                        .min_col_width(58.0)
                                        .show(ui, |ui| {
                                            detail_row(
                                                ui,
                                                palette,
                                                tr("所在图库", "Collections"),
                                                if image.collections.is_empty() {
                                                    tr("无", "None").into()
                                                } else {
                                                    image
                                                        .collections
                                                        .iter()
                                                        .map(|collection| collection.name.as_str())
                                                        .collect::<Vec<_>>()
                                                        .join("、")
                                                },
                                            );
                                            detail_row(
                                                ui,
                                                palette,
                                                tr("创建时间", "Created"),
                                                format_timestamp(image.created_at),
                                            );
                                            detail_row(
                                                ui,
                                                palette,
                                                tr("修改时间", "Modified"),
                                                format_timestamp(image.modified_at),
                                            );
                                            detail_row(
                                                ui,
                                                palette,
                                                tr("导入时间", "Imported"),
                                                format_timestamp(Some(image.imported_at)),
                                            );
                                            detail_row(
                                                ui,
                                                palette,
                                                tr("路径", "Path"),
                                                image
                                                    .path
                                                    .as_ref()
                                                    .map(|path| path.display().to_string())
                                                    .unwrap_or_else(|| {
                                                        tr("正在解析…", "Loading…").into()
                                                    }),
                                            );
                                        });
                                });
                            ui.add_space(10.0);
                            let raw_tags_heading =
                                format!("{}  {}", tr("标签", "Tags"), image.tags.len());
                            let tags_heading =
                                super::fonts::sanitize_ui_text(ui, &raw_tags_heading, 13.0);
                            ui.label(
                                egui::RichText::new(tags_heading.as_ref())
                                    .size(13.0)
                                    .strong(),
                            );
                            ui.add_space(5.0);
                            ui.spacing_mut().item_spacing = egui::vec2(5.0, 5.0);
                            let available = ui.available_width().max(40.0);
                            ui.horizontal_wrapped(|ui| {
                                for tag in &image.tags {
                                    detail_tag(ui, palette, tag, available);
                                }
                            });
                        }
                    });
            });
    }

    if let Some(error) = load_error {
        let canvas = context.available_rect();
        egui::Area::new("native-viewer-load-error".into())
            .pivot(egui::Align2::CENTER_CENTER)
            .fixed_pos(canvas.center())
            .show(context, |ui| {
                ui.set_max_width((canvas.width() - 32.).clamp(80., 420.));
                egui::Frame::new()
                    .fill(palette.panel)
                    .corner_radius(8)
                    .inner_margin(12)
                    .show(ui, |ui| {
                        let safe_error = super::fonts::sanitize_body_text(ui, error);
                        ui.label(
                            egui::RichText::new(safe_error.as_ref()).color(palette.error_text),
                        );
                    });
            });
    }

    if let Some(position) = context_menu_position {
        let menu = egui::Area::new("native-viewer-context-menu".into())
            .order(egui::Order::Foreground)
            .fixed_pos(position)
            .show(context, |ui| {
                egui::Frame::new()
                    .fill(palette.panel)
                    .stroke(egui::Stroke::new(1.0_f32, palette.border))
                    .corner_radius(9)
                    .inner_margin(egui::Margin::symmetric(0, 4))
                    .shadow(egui::epaint::Shadow {
                        offset: [0, 2],
                        blur: 8,
                        spread: 0,
                        color: egui::Color32::from_black_alpha(48),
                    })
                    .show(ui, |ui| {
                        ui.set_min_width(210.0);
                        ui.spacing_mut().item_spacing = egui::vec2(0.0, 0.0);
                        ui.visuals_mut().widgets.inactive.bg_fill = egui::Color32::TRANSPARENT;
                        ui.visuals_mut().widgets.inactive.weak_bg_fill = egui::Color32::TRANSPARENT;
                        ui.visuals_mut().widgets.inactive.bg_stroke = egui::Stroke::NONE;
                        ui.visuals_mut().widgets.hovered.bg_fill = palette.surface_hover;
                        ui.visuals_mut().widgets.hovered.weak_bg_fill = palette.surface_hover;
                        ui.visuals_mut().widgets.hovered.bg_stroke = egui::Stroke::NONE;
                        ui.visuals_mut().widgets.hovered.corner_radius = egui::CornerRadius::ZERO;
                        for (label, action, enabled) in [
                            (
                                tr("复制文件名", "Copy file name"),
                                ContextAction::CopyName,
                                image.is_some(),
                            ),
                            (
                                tr("复制路径", "Copy path"),
                                ContextAction::CopyPath,
                                image.and_then(|value| value.path.as_ref()).is_some(),
                            ),
                            (
                                tr("在文件管理器中显示", "Show in file manager"),
                                ContextAction::Reveal,
                                image.and_then(|value| value.path.as_ref()).is_some(),
                            ),
                            (
                                tr("用其他应用打开", "Open with another app"),
                                ContextAction::OpenWith,
                                image.and_then(|value| value.path.as_ref()).is_some(),
                            ),
                        ] {
                            let safe_label =
                                super::fonts::sanitize_body_text(ui, label).into_owned();
                            if ui
                                .add_enabled(
                                    enabled,
                                    egui::Button::new(safe_label).min_size(egui::vec2(210.0, 32.0)),
                                )
                                .clicked()
                            {
                                actions.context_action = Some(action);
                            }
                        }
                        ui.separator();
                        for (label, action, enabled) in [
                            (
                                if image.is_some_and(|v| v.favorite) {
                                    tr("✓ 取消收藏 (F)", "✓ Unfavorite (F)")
                                } else {
                                    tr("收藏 (F)", "Favorite (F)")
                                },
                                ContextAction::ToggleFavorite,
                                image.is_some(),
                            ),
                            (
                                if view_flags.flip_x {
                                    tr("✓ 水平翻转 (H)", "✓ Flip horizontal (H)")
                                } else {
                                    tr("水平翻转 (H)", "Flip horizontal (H)")
                                },
                                ContextAction::ToggleFlipX,
                                image.is_some(),
                            ),
                            (
                                if view_flags.grayscale {
                                    tr("✓ 灰度检视 (G)", "✓ Grayscale check (G)")
                                } else {
                                    tr("灰度检视 (G)", "Grayscale check (G)")
                                },
                                ContextAction::ToggleGrayscale,
                                image.is_some(),
                            ),
                            (
                                if view_flags.always_on_top {
                                    tr("✓ 取消置顶 (P)", "✓ Unpin window (P)")
                                } else {
                                    tr("窗口置顶 (P)", "Always on top (P)")
                                },
                                ContextAction::ToggleAlwaysOnTop,
                                true,
                            ),
                        ] {
                            let safe_label =
                                super::fonts::sanitize_body_text(ui, label).into_owned();
                            if ui
                                .add_enabled(
                                    enabled,
                                    egui::Button::new(safe_label).min_size(egui::vec2(210.0, 32.0)),
                                )
                                .clicked()
                            {
                                actions.context_action = Some(action);
                            }
                        }
                        ui.separator();
                        match image {
                            Some(image) if !image.collections.is_empty() => {
                                for collection in &image.collections {
                                    let label = if image.collections.len() == 1 {
                                        tr("打开所在图库", "Open collection").to_string()
                                    } else {
                                        format!(
                                            "{}{}",
                                            tr("打开图库：", "Open collection: "),
                                            collection.name
                                        )
                                    };
                                    let safe_label =
                                        super::fonts::sanitize_body_text(ui, &label).into_owned();
                                    if ui
                                        .add(
                                            egui::Button::new(safe_label)
                                                .min_size(egui::vec2(210.0, 32.0)),
                                        )
                                        .clicked()
                                    {
                                        actions.context_action = Some(
                                            ContextAction::OpenCollection(collection.id.clone()),
                                        );
                                    }
                                }
                            }
                            _ => {
                                let safe_none =
                                    super::fonts::sanitize_body_text(ui, tr("无", "None"))
                                        .into_owned();
                                ui.add_enabled(
                                    false,
                                    egui::Button::new(safe_none).min_size(egui::vec2(210.0, 32.0)),
                                );
                            }
                        }
                    });
            });
        // Dismiss on a new primary/middle click outside the menu. The
        // secondary press that opened it is intentionally ignored; treating
        // that press as an outside click makes the menu flash for one frame.
        if context.input(|input| {
            input.pointer.button_pressed(egui::PointerButton::Primary)
                || input.pointer.button_pressed(egui::PointerButton::Middle)
        }) && context
            .pointer_interact_pos()
            .is_some_and(|pointer| !menu.response.rect.contains(pointer))
        {
            actions.close_context_menu = true;
        }
    }

    egui::CentralPanel::default()
        .frame(egui::Frame::new().fill(egui::Color32::TRANSPARENT))
        .show(context, |_| {});
    actions
}

#[test]
fn minimum_window_preserves_title_and_toolbar_hit_targets() {
    let ctx = egui::Context::default();
    let image: ViewerImage = serde_json::from_value(serde_json::json!({
        "imageId": "sample", "displayName": "long-name".repeat(100),
        "importedAt": 0, "availability": "available"
    }))
    .unwrap();
    let mut time = 0.;
    let mut frame = |events| {
        time += 0.05;
        let mut actions = InterfaceActions::default();
        let _ = ctx.run(
            egui::RawInput {
                screen_rect: Some(egui::Rect::from_min_size(
                    egui::Pos2::ZERO,
                    egui::vec2(640., 420.),
                )),
                time: Some(time),
                events,
                ..Default::default()
            },
            |ctx| {
                actions = draw_interface(
                    ctx,
                    Some(&image),
                    9998,
                    10000,
                    1.,
                    true,
                    false,
                    Some("load failed"),
                    ViewerTheme::Light,
                    ViewerAccentPalette::Gold,
                    1.,
                    None,
                    ViewerViewFlags::default(),
                );
                assert_eq!(ctx.available_rect().top(), TOP_CHROME_HEIGHT);
                assert_eq!(ctx.available_rect().right(), 640. - SIDEBAR_WIDTH);
            },
        );
        actions
    };
    frame(vec![]);
    let mut click = |x, y| {
        let pos = egui::pos2(x, y);
        let event = |pressed| egui::Event::PointerButton {
            pos,
            button: egui::PointerButton::Primary,
            pressed,
            modifiers: egui::Modifiers::NONE,
        };
        frame(vec![egui::Event::PointerMoved(pos), event(true)]);
        frame(vec![event(false)])
    };
    assert!(click(615., 17.).close);
    assert!(click(580., 17.).maximize);
    assert!(click(545., 17.).minimize);
    assert!(click(25., 55.).previous);
    assert!(click(58., 55.).next);
    assert!(click(233., 55.).zoom_out);
    assert!(click(367., 55.).zoom_in);
    assert!(click(401., 55.).reset);
    assert!(click(540., 55.).rotate_counterclockwise);
    assert!(click(578., 55.).rotate_clockwise);
    assert!(click(615., 55.).toggle_info);
}

/// A non-interactive activity strip avoids covering the image with a modal or
/// implying a percentage when the decoder cannot provide progress.
pub(super) fn draw_loading(
    context: &egui::Context,
    palette: super::theme::ViewerPalette,
    seconds: f32,
) {
    let canvas = context.available_rect();
    let width = canvas.width() * 0.22;
    let x = canvas.left() + (canvas.width() - width) * (0.5 - 0.5 * (seconds * 4.0).cos());
    let painter = context.layer_painter(egui::LayerId::background());
    painter.rect_filled(
        egui::Rect::from_min_size(canvas.min, egui::vec2(canvas.width(), 3.)),
        0,
        palette.accent_surface,
    );
    painter.rect_filled(
        egui::Rect::from_min_size(egui::pos2(x, canvas.top()), egui::vec2(width, 3.)),
        1,
        palette.accent,
    );
}
