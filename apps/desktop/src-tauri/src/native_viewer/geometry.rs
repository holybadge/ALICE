use super::{FIT_FRACTION, SIDEBAR_WIDTH, TOP_CHROME_HEIGHT};
use winit::dpi::{PhysicalPosition, PhysicalSize};

#[derive(Debug, PartialEq)]
pub(crate) struct StartupBounds {
    pub position: PhysicalPosition<i32>,
    pub size: PhysicalSize<u32>,
    pub minimum: PhysicalSize<u32>,
}

impl StartupBounds {
    // The host knows the work area before the child creates its GPU surface.
    // Image dimensions are physical pixels; only chrome and minimums use DPI.
    pub fn calculate(
        origin: [i32; 2],
        area: [u32; 2],
        dpi: f64,
        image: Option<(u64, u64)>,
        info_visible: bool,
    ) -> Option<Self> {
        if area.contains(&0) || !dpi.is_finite() || dpi <= 0.0 {
            return None;
        }
        let limit = |length: u32, min: f64| {
            let minimum = (min * dpi).round().clamp(1.0, length as f64);
            (minimum, (length as f64 * 0.9).floor().max(minimum))
        };
        let (min_w, max_w) = limit(area[0], 640.0);
        let (min_h, max_h) = limit(area[1], 420.0);
        let (w, h) = match image {
            Some((w, h)) if w > 0 && h > 0 => {
                let sidebar = if info_visible {
                    SIDEBAR_WIDTH as f64 * dpi
                } else {
                    0.0
                };
                let header = TOP_CHROME_HEIGHT as f64 * dpi;
                let w = w as f64 / FIT_FRACTION as f64;
                let h = h as f64 / FIT_FRACTION as f64;
                let factor = ((max_w - sidebar) / w)
                    .min((max_h - header) / h)
                    .clamp(0.0, 1.0);
                (w * factor + sidebar, h * factor + header)
            }
            _ => (1280.0 * dpi, 800.0 * dpi),
        };
        let size = PhysicalSize::new(
            w.ceil().clamp(min_w, max_w) as u32,
            h.ceil().clamp(min_h, max_h) as u32,
        );
        Some(Self {
            position: PhysicalPosition::new(
                origin[0].saturating_add(((area[0] - size.width) / 2) as i32),
                origin[1].saturating_add(((area[1] - size.height) / 2) as i32),
            ),
            size,
            minimum: PhysicalSize::new(min_w as u32, min_h as u32),
        })
    }

    pub fn arguments(&self) -> [String; 7] {
        [
            "--tagger-native-viewer-bounds".into(),
            self.position.x.to_string(),
            self.position.y.to_string(),
            self.size.width.to_string(),
            self.size.height.to_string(),
            self.minimum.width.to_string(),
            self.minimum.height.to_string(),
        ]
    }

    pub fn from_args(args: &[String]) -> Option<Self> {
        let at = args
            .iter()
            .position(|arg| arg == "--tagger-native-viewer-bounds")?;
        let mut values = args[at + 1..].iter();
        let position =
            PhysicalPosition::new(values.next()?.parse().ok()?, values.next()?.parse().ok()?);
        let size = PhysicalSize::new(values.next()?.parse().ok()?, values.next()?.parse().ok()?);
        let minimum = PhysicalSize::new(values.next()?.parse().ok()?, values.next()?.parse().ok()?);
        (minimum.width > 0
            && minimum.height > 0
            && minimum.width <= size.width
            && minimum.height <= size.height)
            .then_some(Self {
                position,
                size,
                minimum,
            })
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn collapsed_sidebar_does_not_reserve_window_space() {
        let size = |visible| {
            StartupBounds::calculate([0, 0], [2560, 1440], 1.5, Some((1000, 600)), visible)
                .unwrap()
                .size
        };
        assert_eq!(size(true).width - size(false).width, 510);
        assert_eq!(size(true).height, size(false).height);
    }

    #[test]
    fn fits_portraits_and_landscapes_on_secondary_monitor() {
        let bounds = |image| {
            StartupBounds::calculate([-1920, 32], [1920, 1048], 1., Some(image), true).unwrap()
        };
        let wide = bounds((8000, 3000));
        let tall = bounds((3000, 8000));
        assert_eq!(wide.size.width, 1728);
        assert_eq!(tall.size.height, 943);
        assert!(wide.size.height < tall.size.height && wide.size.width > tall.size.width);
        assert_eq!(wide.position.x, -1824);
        assert_eq!(tall.position.y, 84);
        let args = tall.arguments();
        assert_eq!(StartupBounds::from_args(&args), Some(tall));
        assert!(StartupBounds::from_args(&args[..6]).is_none());
    }
    #[test]
    fn high_dpi_scales_chrome_not_image_pixels() {
        let bounds =
            |image| StartupBounds::calculate([0, 0], [3840, 2160], 2., image, true).unwrap();
        let normal = bounds(Some((920, 920)));
        assert_eq!(normal.size.width, 1000 + 2 * SIDEBAR_WIDTH as u32);
        assert_eq!(normal.size.height, 1000 + 2 * TOP_CHROME_HEIGHT as u32);
        let tiny = bounds(Some((12, 9)));
        assert_eq!(tiny.size, PhysicalSize::new(1280, 840));
        assert_eq!(bounds(None), bounds(Some((0, 200))));
        assert_eq!(bounds(None).size, PhysicalSize::new(2560, 1600));
    }
    #[test]
    fn smaller_work_area_wins_over_minimum() {
        let area = [920, 600];
        let bounds =
            StartupBounds::calculate([0, 0], area, 1.5, Some((u64::MAX, 1)), true).unwrap();
        assert_eq!(bounds.size, PhysicalSize::new(920, 600));
        assert_eq!(bounds.minimum, bounds.size);
        assert!(StartupBounds::calculate([0, 0], [0, 800], 1.0, None, true).is_none());
    }
}
