use super::text;
use super::theme::ViewerPalette;
use super::ViewerTag;
use chrono::{DateTime, Local};

pub(super) fn format_bytes(value: Option<u64>) -> String {
    let Some(value) = value else {
        return "-".into();
    };
    const UNITS: [&str; 5] = ["B", "KiB", "MiB", "GiB", "TiB"];
    let mut amount = value as f64;
    let mut unit = 0;
    while amount >= 1024.0 && unit < UNITS.len() - 1 {
        amount /= 1024.0;
        unit += 1;
    }
    if unit == 0 {
        format!("{value} {}", UNITS[unit])
    } else {
        format!("{amount:.2} {}", UNITS[unit])
    }
}

pub(super) fn format_timestamp(value: Option<i64>) -> String {
    let Some(value) = value else {
        return "-".into();
    };
    let timestamp = if value.abs() >= 100_000_000_000 {
        DateTime::from_timestamp_millis(value)
    } else {
        DateTime::from_timestamp(value, 0)
    };
    timestamp
        .map(|value| {
            value
                .with_timezone(&Local)
                .format("%Y-%m-%d %H:%M:%S")
                .to_string()
        })
        .unwrap_or_else(|| "-".into())
}

pub(super) fn availability_text(value: &str) -> &str {
    match value {
        "available" => text("可用", "Available"),
        "missing" => text("文件缺失", "File missing"),
        "permission_denied" => text("权限受限", "Access denied"),
        "corrupt" => text("文件损坏", "File damaged"),
        _ => value,
    }
}

#[derive(Clone, Copy)]
pub(super) enum ViewerIcon {
    Minimize,
    Maximize(bool),
    Close,
    Previous,
    Next,
    ZoomOut,
    ZoomIn,
    Fit,
    RotateCounterclockwise,
    RotateClockwise,
    Info(bool),
}

// Screen Y grows downwards. Mirror the complete path, including the arrowhead,
// so the two directions have identical weight at every scale factor.
pub(super) fn rotation_path(center: egui::Pos2, clockwise: bool) -> Vec<egui::Pos2> {
    let sign = if clockwise { 1.0 } else { -1.0 };
    let mut path = Vec::with_capacity(34);
    for i in 0..=32 {
        let angle = (38.0 + 282.0 * i as f32 / 32.0).to_radians();
        path.push(center + egui::vec2(sign * angle.cos(), angle.sin()) * 6.7);
    }
    path.push(center + egui::vec2(sign * 7.5, -2.0));
    path
}

pub(super) fn viewer_icon_button(
    ui: &mut egui::Ui,
    size: egui::Vec2,
    icon: ViewerIcon,
    palette: ViewerPalette,
) -> egui::Response {
    let enabled = ui.is_enabled();
    let sense = if enabled {
        egui::Sense::click()
    } else {
        egui::Sense::hover()
    };
    let (rect, response) = ui.allocate_exact_size(size, sense);
    let selected = matches!(icon, ViewerIcon::Info(true));
    if selected || (response.hovered() && enabled) {
        ui.painter().rect_filled(
            rect,
            egui::CornerRadius::same(7),
            if matches!(icon, ViewerIcon::Close) {
                palette.danger_hover
            } else if selected {
                palette.accent_surface
            } else {
                palette.surface_hover
            },
        );
    }
    if response.has_focus() || (selected && response.hovered()) {
        ui.painter().rect_stroke(
            rect,
            7,
            egui::Stroke::new(1.5_f32, palette.accent),
            egui::StrokeKind::Inside,
        );
    }
    let color = if enabled {
        palette.text
    } else {
        palette.muted_text.gamma_multiply(0.48)
    };
    let stroke = egui::Stroke::new(1.65_f32, color);
    let icon_rect = egui::Rect::from_center_size(rect.center(), egui::vec2(17.0, 17.0));
    let painter = ui.painter();
    let center = icon_rect.center();
    match icon {
        ViewerIcon::Minimize => {
            painter.line_segment(
                [
                    egui::pos2(center.x - 6.0, center.y + 3.5),
                    egui::pos2(center.x + 6.0, center.y + 3.5),
                ],
                stroke,
            );
        }
        ViewerIcon::Maximize(false) => {
            painter.rect_stroke(
                icon_rect.shrink(2.5),
                egui::CornerRadius::ZERO,
                stroke,
                egui::StrokeKind::Middle,
            );
        }
        ViewerIcon::Maximize(true) => {
            let back = egui::Rect::from_min_size(
                icon_rect.min + egui::vec2(4.0, 1.5),
                egui::vec2(10.0, 10.0),
            );
            let front = egui::Rect::from_min_size(
                icon_rect.min + egui::vec2(1.5, 4.0),
                egui::vec2(10.0, 10.0),
            );
            painter.rect_stroke(back, 0.0, stroke, egui::StrokeKind::Middle);
            painter.rect_filled(front, 0.0, palette.header);
            painter.rect_stroke(front, 0.0, stroke, egui::StrokeKind::Middle);
        }
        ViewerIcon::Close => {
            painter.line_segment(
                [center - egui::vec2(5.0, 5.0), center + egui::vec2(5.0, 5.0)],
                stroke,
            );
            painter.line_segment(
                [
                    center + egui::vec2(-5.0, 5.0),
                    center + egui::vec2(5.0, -5.0),
                ],
                stroke,
            );
        }
        ViewerIcon::Previous | ViewerIcon::Next => {
            let direction = if matches!(icon, ViewerIcon::Previous) {
                -1.0
            } else {
                1.0
            };
            painter.add(egui::Shape::line(
                vec![
                    center + egui::vec2(-3.0 * direction, -6.0),
                    center + egui::vec2(4.0 * direction, 0.0),
                    center + egui::vec2(-3.0 * direction, 6.0),
                ],
                stroke,
            ));
        }
        ViewerIcon::ZoomOut | ViewerIcon::ZoomIn => {
            painter.circle_stroke(center - egui::vec2(1.5, 1.5), 5.0, stroke);
            painter.line_segment(
                [center + egui::vec2(2.2, 2.2), center + egui::vec2(6.5, 6.5)],
                stroke,
            );
            painter.line_segment(
                [
                    center + egui::vec2(-4.2, -1.5),
                    center + egui::vec2(1.2, -1.5),
                ],
                stroke,
            );
            if matches!(icon, ViewerIcon::ZoomIn) {
                painter.line_segment(
                    [
                        center + egui::vec2(-1.5, -4.2),
                        center + egui::vec2(-1.5, 1.2),
                    ],
                    stroke,
                );
            }
        }
        ViewerIcon::Fit => {
            for (start, horizontal, vertical) in [
                (icon_rect.left_top() + egui::vec2(2.0, 2.0), 1.0, 1.0),
                (icon_rect.right_top() + egui::vec2(-2.0, 2.0), -1.0, 1.0),
                (icon_rect.left_bottom() + egui::vec2(2.0, -2.0), 1.0, -1.0),
                (
                    icon_rect.right_bottom() + egui::vec2(-2.0, -2.0),
                    -1.0,
                    -1.0,
                ),
            ] {
                painter.line_segment([start, start + egui::vec2(4.5 * horizontal, 0.0)], stroke);
                painter.line_segment([start, start + egui::vec2(0.0, 4.5 * vertical)], stroke);
            }
        }
        ViewerIcon::RotateCounterclockwise | ViewerIcon::RotateClockwise => {
            let clockwise = matches!(icon, ViewerIcon::RotateClockwise);
            let path = rotation_path(center, clockwise);
            let tip = *path.last().unwrap();
            let side = if clockwise { 1.0 } else { -1.0 };
            painter.add(egui::Shape::line(path, stroke));
            painter.add(egui::Shape::line(
                vec![
                    tip + egui::vec2(-4.5 * side, 0.),
                    tip,
                    tip + egui::vec2(0., -4.5),
                ],
                stroke,
            ));
        }
        ViewerIcon::Info(open) => {
            let panel = icon_rect.shrink2(egui::vec2(0.5, 1.5));
            painter.rect_stroke(panel, 2, stroke, egui::StrokeKind::Inside);
            let edge = panel.right() - 5.5;
            painter.vline(edge, panel.y_range(), stroke);
            if open {
                painter.rect_filled(
                    egui::Rect::from_min_max(
                        egui::pos2(edge, panel.top() + 1.),
                        panel.right_bottom() - egui::vec2(1., 1.),
                    ),
                    1,
                    color,
                );
            }
        }
    }
    response
}

pub(super) fn detail_metric(ui: &mut egui::Ui, palette: ViewerPalette, label: &str, value: String) {
    ui.set_min_height(41.0);
    let safe_label = super::fonts::sanitize_ui_text(ui, label, 11.5);
    let safe_value = super::fonts::sanitize_ui_text(ui, &value, 12.5);
    ui.label(
        egui::RichText::new(safe_label.as_ref())
            .size(11.5)
            .color(palette.muted_text),
    );
    ui.add(
        egui::Label::new(egui::RichText::new(safe_value.as_ref()).size(12.5).strong())
            .selectable(true)
            .truncate(),
    );
}

pub(super) fn detail_row(ui: &mut egui::Ui, palette: ViewerPalette, label: &str, value: String) {
    let safe_label = super::fonts::sanitize_ui_text(ui, label, 11.5);
    let safe_value = super::fonts::sanitize_ui_text(ui, &value, 12.0);
    ui.label(
        egui::RichText::new(safe_label.as_ref())
            .size(11.5)
            .color(palette.muted_text),
    );
    ui.add(
        egui::Label::new(egui::RichText::new(safe_value.as_ref()).size(12.0))
            .selectable(true)
            .wrap(),
    );
    ui.end_row();
}

pub(super) fn detail_tag(
    ui: &mut egui::Ui,
    palette: ViewerPalette,
    tag: &ViewerTag,
    available: f32,
) -> egui::Response {
    let (color, category_name) = match tag.category {
        4 => (palette.role_tag, text("角色", "Character")),
        9 => (palette.rating_tag, text("分级", "Rating")),
        _ => (palette.regular_tag, text("常规", "General")),
    };
    let visible_name = tag.display_name.as_deref().unwrap_or(&tag.name);
    let safe_visible_name = super::fonts::sanitize_ui_text(ui, visible_name, 12.0);
    let galley = ui.fonts(|fonts| {
        fonts.layout(
            safe_visible_name.into_owned(),
            egui::FontId::proportional(12.0),
            palette.text,
            (available - 14.0).max(1.0),
        )
    });
    // Reserve the complete chip before painting its frame, so the parent
    // wrapping row can move it to the next line instead of squeezing its text.
    let hover_title = match tag.display_name.as_deref() {
        Some(display) if display != tag.name => format!("{display}\n{}", tag.name),
        _ => tag.name.clone(),
    };
    let raw_hover = format!(
        "{}\n{}（category {}） | {}{}",
        hover_title,
        category_name,
        tag.category,
        tag.source,
        tag.confidence
            .map(|value| format!(" | {value:.3}"))
            .unwrap_or_default()
    );
    let safe_hover = super::fonts::sanitize_body_text(ui, &raw_hover).into_owned();
    ui.allocate_ui_with_layout(
        galley.size() + egui::vec2(14.0, 8.0),
        egui::Layout::top_down(egui::Align::Min),
        |ui| {
            egui::Frame::new()
                .fill(color)
                .stroke(egui::Stroke::new(1.0_f32, palette.border))
                .corner_radius(4)
                .inner_margin(egui::Margin::symmetric(6, 3))
                .show(ui, |ui| {
                    // Keep the complete name for selection and copying.
                    ui.add(egui::Label::new(galley).selectable(true))
                })
                .inner
        },
    )
    .inner
    .on_hover_text(safe_hover)
}
