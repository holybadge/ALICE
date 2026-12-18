use image::{metadata::Cicp, ConvertColorOptions, DynamicImage, RgbaImage};
use moxcms::{ColorProfile, DataColorSpace, Layout, Transform8BitExecutor, TransformOptions};
use std::sync::{Arc, OnceLock};

// Reject oversized or malformed embedded ICC blobs before handing them to CMS parsing.
const MAX_ICC_PROFILE_BYTES: usize = 16 * 1024 * 1024;

fn srgb_profile() -> &'static ColorProfile {
    static SRGB: OnceLock<ColorProfile> = OnceLock::new();
    SRGB.get_or_init(ColorProfile::new_srgb)
}

fn transform_options_for(profile: &ColorProfile) -> TransformOptions {
    TransformOptions {
        rendering_intent: profile.rendering_intent,
        ..TransformOptions::default()
    }
}

pub(super) struct RgbaColorTransform {
    source_space: DataColorSpace,
    executor: Arc<Transform8BitExecutor>,
}

impl RgbaColorTransform {
    pub(super) fn from_icc(icc_bytes: &[u8]) -> Option<Self> {
        if icc_bytes.is_empty() || icc_bytes.len() > MAX_ICC_PROFILE_BYTES {
            return None;
        }
        let source = ColorProfile::new_from_slice(icc_bytes).ok()?;
        let options = transform_options_for(&source);
        let dst = srgb_profile();
        match source.color_space {
            DataColorSpace::Rgb => {
                let executor = source
                    .create_transform_8bit(Layout::Rgba, dst, Layout::Rgba, options)
                    .ok()?;
                Some(Self {
                    source_space: DataColorSpace::Rgb,
                    executor,
                })
            }
            DataColorSpace::Gray => {
                let executor = source
                    .create_transform_8bit(Layout::GrayAlpha, dst, Layout::Rgba, options)
                    .ok()?;
                Some(Self {
                    source_space: DataColorSpace::Gray,
                    executor,
                })
            }
            // CMYK/other device spaces are already converted to RGB by `image` decoders
            // (e.g. zune-jpeg) before returning `DynamicImage`; applying a CMYK ICC directly
            // to RGB buffers would misinterpret channel layouts.
            _ => None,
        }
    }

    pub(super) fn apply_rgba(&self, rgba: &mut RgbaImage) {
        let pixels = rgba.as_mut();
        if pixels.is_empty() {
            return;
        }
        match self.source_space {
            DataColorSpace::Rgb => {
                let mut converted = vec![0_u8; pixels.len()];
                if self.executor.transform(pixels, &mut converted).is_ok() {
                    pixels.copy_from_slice(&converted);
                }
            }
            DataColorSpace::Gray => {
                let pixel_count = pixels.len() / 4;
                let mut gray_alpha = Vec::with_capacity(pixel_count * 2);
                for px in pixels.chunks_exact(4) {
                    gray_alpha.push(px[0]);
                    gray_alpha.push(px[3]);
                }
                let mut converted = vec![0_u8; pixels.len()];
                if self.executor.transform(&gray_alpha, &mut converted).is_ok() {
                    pixels.copy_from_slice(&converted);
                }
            }
            _ => {}
        }
    }
}

/// Convert a decoded `DynamicImage` into sRGB when an embedded ICC profile or non-sRGB CICP
/// metadata is present. Any malformed or unsupported profile falls back cleanly to the
/// unmodified pixels so image viewing is never blocked.
pub(super) fn convert_dynamic_to_srgb(
    mut image: DynamicImage,
    icc_profile: Option<&[u8]>,
) -> DynamicImage {
    if let Some(icc_bytes) = icc_profile {
        if let Some(transform) = RgbaColorTransform::from_icc(icc_bytes) {
            let mut rgba = image.into_rgba8();
            transform.apply_rgba(&mut rgba);
            return DynamicImage::ImageRgba8(rgba);
        }
    }

    if image.color_space() != Cicp::SRGB {
        let _ = image.apply_color_space(Cicp::SRGB, ConvertColorOptions::default());
    }
    image
}

#[cfg(test)]
mod tests {
    use super::*;
    use image::{codecs::png::PngEncoder, ImageEncoder, Rgba};

    #[test]
    fn display_p3_icc_transforms_to_srgb_and_preserves_alpha() {
        let p3_icc = ColorProfile::new_display_p3()
            .encode()
            .expect("encode display p3 icc");
        // Mid-saturated P3 green (100, 180, 100) maps to a noticeably higher sRGB green
        // and lower sRGB red because Display P3 has wider primaries than sRGB.
        let src = DynamicImage::ImageRgba8(RgbaImage::from_pixel(4, 4, Rgba([100, 180, 100, 137])));
        let converted = convert_dynamic_to_srgb(src, Some(&p3_icc)).into_rgba8();
        let px = *converted.get_pixel(0, 0);
        assert_eq!(px[3], 137, "alpha channel must be preserved verbatim");
        assert!(
            px[1] > 180 && px[0] < 100,
            "expected P3 green to expand toward sRGB gamut, got {px:?}"
        );
    }

    #[test]
    fn adobe_rgb_icc_transforms_green_into_srgb() {
        let adobe_icc = ColorProfile::new_adobe_rgb()
            .encode()
            .expect("encode adobe rgb icc");
        let src = DynamicImage::ImageRgba8(RgbaImage::from_pixel(2, 2, Rgba([80, 170, 80, 255])));
        let converted = convert_dynamic_to_srgb(src, Some(&adobe_icc)).into_rgba8();
        let px = *converted.get_pixel(0, 0);
        assert_eq!(px[3], 255);
        assert!(
            px[1] > 170 && px[0] < 80,
            "expected Adobe RGB green to expand in sRGB, got {px:?}"
        );
    }

    #[test]
    fn srgb_icc_roundtrip_is_color_accurate() {
        let srgb_icc = ColorProfile::new_srgb().encode().expect("encode srgb icc");
        let original = Rgba([64, 128, 212, 200]);
        let src = DynamicImage::ImageRgba8(RgbaImage::from_pixel(2, 2, original));
        let converted = convert_dynamic_to_srgb(src, Some(&srgb_icc)).into_rgba8();
        let px = *converted.get_pixel(0, 0);
        assert_eq!(px[3], original[3]);
        for channel in 0..3 {
            assert!(
                px[channel].abs_diff(original[channel]) <= 1,
                "channel {channel} drifted too far: {px:?} vs {original:?}"
            );
        }
    }

    #[test]
    fn grayscale_icc_with_custom_gamma_transforms_and_preserves_alpha() {
        let linear_gray_icc = ColorProfile::new_gray_with_gamma(1.0)
            .encode()
            .expect("encode linear gray icc");
        // Linear gray 0.5 (~128) encoded into sRGB should brighten to ~187.
        let src = DynamicImage::ImageRgba8(RgbaImage::from_pixel(2, 2, Rgba([128, 128, 128, 99])));
        let converted = convert_dynamic_to_srgb(src, Some(&linear_gray_icc)).into_rgba8();
        let px = *converted.get_pixel(0, 0);
        assert_eq!(px[3], 99);
        assert!(
            px[0] > 175 && px[0] < 200 && px[0] == px[1] && px[1] == px[2],
            "expected linear gray 128 -> sRGB ~187, got {px:?}"
        );
    }

    #[test]
    fn malformed_or_empty_icc_falls_back_without_altering_pixels() {
        let original = Rgba([42, 150, 210, 180]);
        for bad in [&b""[..], &b"not-a-valid-icc-profile"[..]] {
            let src = DynamicImage::ImageRgba8(RgbaImage::from_pixel(2, 2, original));
            let out = convert_dynamic_to_srgb(src, Some(bad)).into_rgba8();
            assert_eq!(*out.get_pixel(0, 0), original);
        }
    }

    #[test]
    fn png_with_embedded_display_p3_icc_decodes_into_srgb() {
        let p3_icc = ColorProfile::new_display_p3()
            .encode()
            .expect("encode display p3 icc");
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("p3.png");
        let raw = RgbaImage::from_pixel(4, 4, Rgba([100, 180, 100, 210]));
        {
            let file = std::fs::File::create(&path).unwrap();
            let mut encoder = PngEncoder::new(file);
            encoder
                .set_icc_profile(p3_icc)
                .expect("png encoder supports icc profile");
            encoder
                .write_image(raw.as_raw(), 4, 4, image::ExtendedColorType::Rgba8)
                .expect("encode png");
        }
        let decoded = super::super::decode::decode_image(&path)
            .expect("decode png with icc")
            .into_rgba8();
        let px = *decoded.get_pixel(0, 0);
        assert_eq!(px[3], 210);
        assert!(
            px[1] > 180 && px[0] < 100,
            "end-to-end PNG decode should apply embedded Display P3 ICC, got {px:?}"
        );
    }

    #[test]
    fn cicp_display_p3_without_icc_converts_to_srgb() {
        let mut src =
            DynamicImage::ImageRgba8(RgbaImage::from_pixel(2, 2, Rgba([100, 180, 100, 222])));
        src.set_color_space(Cicp::DISPLAY_P3)
            .expect("set Display P3 cicp");
        let converted = convert_dynamic_to_srgb(src, None).into_rgba8();
        let px = *converted.get_pixel(0, 0);
        assert_eq!(px[3], 222);
        assert!(
            px[1] > 180 && px[0] < 100,
            "expected CICP Display P3 to convert to sRGB, got {px:?}"
        );
    }
}
