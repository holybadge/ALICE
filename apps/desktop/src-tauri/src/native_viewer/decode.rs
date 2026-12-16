use super::{gpu::Frame, ViewerEvent, ViewerImage};
use base64::{engine::general_purpose::STANDARD as BASE64, Engine as _};
use image::{DynamicImage, ImageDecoder, ImageReader, RgbaImage};
use std::{
    io::Cursor,
    path::PathBuf,
    sync::mpsc,
    time::{Duration, Instant, SystemTime},
};

const PREFETCH_BYTES: u64 = 96 * 1024 * 1024;
const PREFETCH_IDLE: Duration = Duration::from_millis(100);

#[derive(Clone, Debug, PartialEq)]
pub(super) struct Source {
    id: String,
    path: PathBuf,
    size: u64,
}

impl Source {
    pub(super) fn resolved(image: &ViewerImage) -> Option<Self> {
        Some(Self {
            id: image.image_id.clone(),
            path: image.path.clone()?,
            size: image.expected_file_size?,
        })
    }

    fn validate(&self) -> Result<Option<SystemTime>, String> {
        let metadata = std::fs::symlink_metadata(&self.path).map_err(|e| e.to_string())?;
        if !metadata.is_file() || metadata.len() != self.size {
            return Err("image identity changed after it was resolved".into());
        }
        Ok(metadata.modified().ok())
    }
}

pub(super) enum DecodeRequest {
    Display(u64, Source),
    Warm(Source),
}

struct Prepared<T> {
    source: Source,
    modified: SystemTime,
    frame: T,
}

fn fits_budget(width: u32, height: u32, decoded_bytes: u64) -> bool {
    u64::from(width) * u64::from(height) <= PREFETCH_BYTES / 4 && decoded_bytes <= PREFETCH_BYTES
}

fn prepare<T>(source: Source, upload: impl FnOnce(RgbaImage) -> T) -> Option<Prepared<T>> {
    let modified = source.validate().ok()??;
    let mut reader = ImageReader::open(&source.path)
        .ok()?
        .with_guessed_format()
        .ok()?;
    let mut limits = image::Limits::default();
    limits.max_alloc = Some(PREFETCH_BYTES);
    reader.limits(limits);
    let decoder = reader.into_decoder().ok()?;
    // Check the actual file header, not optional gallery metadata.
    let (width, height) = decoder.dimensions();
    if !fits_budget(width, height, decoder.total_bytes()) {
        return None;
    }
    let pixels = oriented(decoder).ok()?.into_rgba8();
    Some(Prepared {
        source,
        modified,
        frame: upload(pixels),
    })
}

enum Decoded<T> {
    Ready(T),
    Upload(RgbaImage),
}

fn decode<T>(source: &Source, prepared: Option<Prepared<T>>) -> Result<Decoded<T>, String> {
    let modified = source.validate()?;
    if let Some(hit) = prepared.filter(|p| p.source == *source && Some(p.modified) == modified) {
        eprintln!("native viewer prefetch hit: id={}", source.id);
        return Ok(Decoded::Ready(hit.frame));
    }
    Ok(Decoded::Upload(decode_image(&source.path)?.into_rgba8()))
}

// A warm request is only sent after the visible original is ready. Coalesce
// rapid navigation and avoid starting speculative work while the user pages.
pub(super) fn run_decoder(
    receiver: mpsc::Receiver<DecodeRequest>,
    upload: impl Fn(&RgbaImage) -> Frame,
    send: impl Fn(ViewerEvent) -> bool,
) {
    let mut prepared = None;
    while let Ok(mut request) = receiver.recv() {
        loop {
            while let Ok(newer) = receiver.try_recv() {
                request = newer;
            }
            match request {
                DecodeRequest::Warm(source) => match receiver.recv_timeout(PREFETCH_IDLE) {
                    Ok(newer) => {
                        request = newer;
                        continue;
                    }
                    Err(mpsc::RecvTimeoutError::Disconnected) => return,
                    Err(mpsc::RecvTimeoutError::Timeout) => {
                        drop(prepared.take());
                        prepared = prepare(source, |pixels| upload(&pixels));
                    }
                },
                DecodeRequest::Display(generation, source) => {
                    let started = Instant::now();
                    let event = match decode(&source, prepared.take()) {
                        Ok(result) => {
                            // Do not stage a superseded page on the GPU.
                            if let Ok(newer) = receiver.try_recv() {
                                request = newer;
                                continue;
                            }
                            let decode_millis = started.elapsed().as_millis();
                            let upload_started = Instant::now();
                            let frame = match result {
                                Decoded::Ready(frame) => frame,
                                Decoded::Upload(rgba) => upload(&rgba),
                            };
                            ViewerEvent::Decoded {
                                generation,
                                image_id: source.id,
                                frame,
                                decode_millis,
                                upload_millis: upload_started.elapsed().as_millis(),
                            }
                        }
                        Err(message) => ViewerEvent::DecodeFailed {
                            generation,
                            image_id: source.id,
                            message,
                        },
                    };
                    if !send(event) {
                        return;
                    }
                }
            }
            break;
        }
    }
}

pub(crate) fn decode_image(path: &PathBuf) -> Result<DynamicImage, String> {
    let reader = ImageReader::open(path)
        .map_err(|error| error.to_string())?
        .with_guessed_format()
        .map_err(|error| error.to_string())?;
    decode_image_reader(reader)
}

pub(super) fn decode_image_reader<R>(reader: ImageReader<R>) -> Result<DynamicImage, String>
where
    R: std::io::BufRead + std::io::Seek,
{
    oriented(reader.into_decoder().map_err(|error| error.to_string())?)
}

fn oriented(mut decoder: impl ImageDecoder) -> Result<DynamicImage, String> {
    let orientation = decoder.orientation().map_err(|error| error.to_string())?;
    let mut image = DynamicImage::from_decoder(decoder).map_err(|error| error.to_string())?;
    image.apply_orientation(orientation);
    Ok(image)
}

pub(super) fn decode_data_url(source: &str) -> Result<DynamicImage, String> {
    let (metadata, encoded) = source
        .split_once(',')
        .ok_or_else(|| "invalid preview data URL".to_string())?;
    if !metadata.starts_with("data:image/") || !metadata.ends_with(";base64") {
        return Err("unsupported preview data URL".into());
    }
    let bytes = BASE64.decode(encoded).map_err(|error| error.to_string())?;
    let mut reader = ImageReader::new(Cursor::new(bytes))
        .with_guessed_format()
        .map_err(|e| e.to_string())?;
    let mut limits = image::Limits::default();
    limits.max_image_width = Some(1024);
    limits.max_image_height = Some(1024);
    reader.limits(limits);
    reader.decode().map_err(|error| error.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn warm_limits_cover_actual_format_and_rgba_expansion() {
        assert!(fits_budget(6144, 4096, PREFETCH_BYTES));
        assert!(!fits_budget(6144, 4097, 1));
        assert!(!fits_budget(2048, 2048, PREFETCH_BYTES + 1));
        assert!(!fits_budget(u32::MAX, u32::MAX, 1));
    }

    #[test]
    fn warm_frame_is_reused_only_after_revalidation() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("page.png");
        RgbaImage::new(14, 9).save(&path).unwrap();
        let src = Source {
            id: "next".into(),
            size: path.metadata().unwrap().len(),
            path,
        };
        let warm = || prepare(src.clone(), |pixels| pixels.dimensions()).unwrap();
        assert!(matches!(
            decode(&src, Some(warm())),
            Ok(Decoded::Ready((14, 9)))
        ));
        let mut stale = warm();
        stale.modified = SystemTime::UNIX_EPOCH;
        assert!(matches!(decode(&src, Some(stale)), Ok(Decoded::Upload(_))));
        let frame = warm();
        std::fs::write(&src.path, b"changed").unwrap();
        assert!(decode(&src, Some(frame)).is_err());
    }

    #[test]
    fn newest_page_supersedes_queued_prefetch_and_older_pages() {
        let (tx, rx) = mpsc::channel();
        let src = Source {
            id: "test".into(),
            path: PathBuf::new(),
            size: 0,
        };
        tx.send(DecodeRequest::Warm(src.clone())).unwrap();
        tx.send(DecodeRequest::Display(7, src.clone())).unwrap();
        tx.send(DecodeRequest::Display(8, src)).unwrap();
        drop(tx);
        let events = std::cell::Cell::new(0);
        run_decoder(
            rx,
            |_| unreachable!(),
            |e| {
                assert!(matches!(e, ViewerEvent::DecodeFailed { generation: 8, .. }));
                events.set(events.get() + 1);
                true
            },
        );
        assert_eq!(events.get(), 1);
    }
}
