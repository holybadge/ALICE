use super::decode::{decode_data_url, run_decoder, DecodeRequest, Source};
use super::gpu::GpuState;
use super::theme::{apply_theme, configure_egui, viewer_palette};
use super::ui::{
    draw_interface, resize_cursor, resize_direction, ContextAction, InterfaceActions,
    ViewerViewFlags,
};
use super::{
    actual_pixel_scale, constrained_offset, StartupBounds, ViewerAccentPalette, ViewerCommand,
    ViewerEvent, ViewerImage, ViewerTheme, TOP_CHROME_HEIGHT,
};
use std::{
    collections::{HashMap, HashSet},
    io::{self, Write},
    sync::{mpsc, Arc},
    thread,
    time::{Duration, Instant},
};
use winit::{
    application::ApplicationHandler,
    dpi::{LogicalSize, PhysicalPosition, PhysicalSize},
    event::{ElementState, KeyEvent, MouseButton, MouseScrollDelta, WindowEvent},
    event_loop::{ActiveEventLoop, ControlFlow, EventLoopProxy},
    keyboard::{Key, NamedKey},
    window::{Icon, ResizeDirection, Window, WindowAttributes, WindowId, WindowLevel},
};

fn advance_sidebar(fraction: f32, visible: bool, elapsed_seconds: f32) -> f32 {
    let step = elapsed_seconds / 0.15;
    if visible {
        (fraction + step).min(1.0)
    } else {
        (fraction - step).max(0.0)
    }
}

pub(super) struct ViewerApp {
    gpu: Option<GpuState>,
    proxy: EventLoopProxy<ViewerEvent>,
    window: Option<Arc<Window>>,
    images: Vec<ViewerImage>,
    index: usize,
    generation: u64,
    cursor: PhysicalPosition<f64>,
    drag_origin: Option<(PhysicalPosition<f64>, [f32; 2])>,
    decode_sender: Option<mpsc::Sender<DecodeRequest>>,
    decode_thread: Option<thread::JoinHandle<()>>,
    pending_resolutions: HashSet<String>,
    previews: HashMap<String, Option<String>>,
    direction: isize,
    egui_context: egui::Context,
    egui_state: Option<egui_winit::State>,
    info_visible: bool,
    info_fraction: f32,
    sidebar_tick: Option<Instant>,
    theme: ViewerTheme,
    accent_palette: ViewerAccentPalette,
    context_menu_position: Option<egui::Pos2>,
    load_error: Option<String>,
    load_started: Option<Instant>,
    page_request_pending: bool,
    always_on_top: bool,
    animation_frames: Vec<(super::gpu::Frame, Duration)>,
    animation_index: usize,
    animation_next_tick: Option<Instant>,
    animation_paused: bool,
    bounds: Option<StartupBounds>,
}

impl ViewerApp {
    pub(super) fn new(proxy: EventLoopProxy<ViewerEvent>, bounds: Option<StartupBounds>) -> Self {
        let egui_context = egui::Context::default();
        configure_egui(&egui_context);
        let info_visible = std::env::var(super::sidebar::INFO_VISIBLE)
            .ok()
            .and_then(|value| value.parse().ok())
            .unwrap_or(true);
        Self {
            gpu: None,
            window: None,
            images: vec![],
            index: 0,
            generation: 0,
            cursor: PhysicalPosition::new(0.0, 0.0),
            drag_origin: None,
            proxy,
            decode_sender: None,
            decode_thread: None,
            pending_resolutions: HashSet::new(),
            previews: HashMap::new(),
            direction: 1,
            egui_context,
            egui_state: None,
            info_visible,
            info_fraction: if info_visible { 1.0 } else { 0.0 },
            sidebar_tick: None,
            theme: ViewerTheme::Dark,
            accent_palette: ViewerAccentPalette::Gold,
            context_menu_position: None,
            load_error: None,
            load_started: None,
            page_request_pending: false,
            always_on_top: false,
            animation_frames: Vec::new(),
            animation_index: 0,
            animation_next_tick: None,
            animation_paused: false,
            bounds,
        }
    }

    fn reset_view(&mut self) {
        if let Some(gpu) = &mut self.gpu {
            gpu.uniform.offset = [0.0, 0.0];
            gpu.uniform.scale = 1.0;
            gpu.uniform.rotation_quarters = 0.0;
            gpu.uniform.flip_x = 1.0;
            gpu.uniform.grayscale = 0.0;
        }
    }

    fn toggle_flip_x(&mut self) {
        if let Some(gpu) = &mut self.gpu {
            gpu.uniform.flip_x = if gpu.uniform.flip_x < 0.0 { 1.0 } else { -1.0 };
        }
        self.request_redraw();
    }

    fn toggle_grayscale(&mut self) {
        if let Some(gpu) = &mut self.gpu {
            gpu.uniform.grayscale = if gpu.uniform.grayscale > 0.5 {
                0.0
            } else {
                1.0
            };
        }
        self.request_redraw();
    }

    fn toggle_always_on_top(&mut self) {
        self.always_on_top = !self.always_on_top;
        if let Some(window) = &self.window {
            window.set_window_level(if self.always_on_top {
                WindowLevel::AlwaysOnTop
            } else {
                WindowLevel::Normal
            });
        }
        self.request_redraw();
    }

    fn update_current_attributes(&mut self, favorite: bool, rating: Option<i64>) {
        let Some(image) = self.images.get_mut(self.index) else {
            return;
        };
        let sanitized_rating = rating.filter(|value| (1..=5).contains(value));
        image.favorite = favorite;
        image.rating = sanitized_rating;
        println!(
            "{}",
            serde_json::json!({
                "event": "updateAttributes",
                "imageId": image.image_id,
                "favorite": favorite,
                "rating": sanitized_rating,
            })
        );
        let _ = io::stdout().flush();
        self.request_redraw();
    }

    fn toggle_current_favorite(&mut self) {
        let Some(image) = self.images.get(self.index) else {
            return;
        };
        let next_favorite = !image.favorite;
        let rating = image.rating;
        self.update_current_attributes(next_favorite, rating);
    }

    fn set_current_rating(&mut self, rating: Option<i64>) {
        let Some(image) = self.images.get(self.index) else {
            return;
        };
        let favorite = image.favorite;
        self.update_current_attributes(favorite, rating);
    }

    fn constrain(&mut self) {
        if let Some(gpu) = &mut self.gpu {
            gpu.uniform.offset = constrained_offset(gpu.uniform, gpu.uniform.offset);
        }
    }

    fn request_redraw(&self) {
        self.window.as_ref().map(|window| window.request_redraw());
    }

    fn toggle_actual_pixel_scale(&mut self) {
        let Some(gpu) = &mut self.gpu else {
            return;
        };
        let target = actual_pixel_scale(gpu.uniform);
        if (gpu.uniform.scale - target).abs() < 0.015 {
            gpu.uniform.scale = 1.0;
            gpu.uniform.offset = [0.0, 0.0];
        } else {
            gpu.uniform.scale = target;
            gpu.uniform.offset = constrained_offset(gpu.uniform, [0.0, 0.0]);
        }
        self.request_redraw();
    }

    fn toggle_animation_play(&mut self) {
        if self.animation_frames.len() <= 1 {
            return;
        }
        self.animation_paused = !self.animation_paused;
        if self.animation_paused {
            self.animation_next_tick = None;
        } else {
            let delay = self.animation_frames[self.animation_index].1;
            self.animation_next_tick = Some(Instant::now() + delay);
        }
        self.request_redraw();
    }

    fn step_animation_frame(&mut self, delta: isize) {
        let count = self.animation_frames.len();
        if count <= 1 {
            return;
        }
        self.animation_paused = true;
        self.animation_next_tick = None;
        let next = (self.animation_index as isize + delta).rem_euclid(count as isize) as usize;
        self.animation_index = next;
        if let Some(gpu) = &mut self.gpu {
            gpu.present(self.animation_frames[next].0.clone());
        }
        self.request_redraw();
    }

    fn load_current(&mut self) {
        self.generation += 1;
        self.load_error = None;
        self.load_started = Some(Instant::now());
        self.animation_frames.clear();
        self.animation_index = 0;
        self.animation_next_tick = None;
        self.animation_paused = false;
        self.reset_view();
        if let Some(gpu) = &mut self.gpu {
            // Never pair a new title or sidebar with the previous original.
            gpu.clear_tiles();
        }
        self.show_preview();
        if let Some(window) = &self.window {
            window.set_title("ALICE");
            window.request_redraw();
        }
        self.start_decode();
        // Keep only this three-page window, including negative cache entries.
        let nearby = [0, self.direction, -self.direction]
            .into_iter()
            .filter_map(|delta| self.images.get(self.index.checked_add_signed(delta)?))
            .collect::<Vec<_>>();
        self.previews
            .retain(|id, _| nearby.iter().any(|image| image.image_id == *id));
        for image in nearby {
            if image.path.is_none() && self.pending_resolutions.insert(image.image_id.clone()) {
                println!(
                    "{}",
                    serde_json::json!({"event":"resolve", "imageId":image.image_id})
                );
            }
            if image.preview_data_url.is_none() && !self.previews.contains_key(&image.image_id) {
                self.previews.insert(image.image_id.clone(), None);
                println!(
                    "{}",
                    serde_json::json!({"event":"preview", "imageId":image.image_id})
                );
            }
        }
        let _ = io::stdout().flush();
    }

    fn show_preview(&mut self) {
        let Some(image) = self.images.get(self.index) else {
            return;
        };
        let Some(gpu) = &mut self.gpu else { return };
        let source = image
            .preview_data_url
            .as_deref()
            .or_else(|| self.previews.get(&image.image_id)?.as_deref());
        let Some(preview) = source.and_then(|data| decode_data_url(data).ok()) else {
            return;
        };
        let rgba = preview.into_rgba8();
        let display_size = image
            .width
            .zip(image.height)
            .and_then(|(w, h)| Some([u32::try_from(w).ok()?, u32::try_from(h).ok()?]))
            .filter(|size| !size.contains(&0));
        gpu.present(gpu.uploader.upload(&rgba, display_size));
        eprintln!("native viewer preview ready: id={}", image.image_id);
        self.request_redraw();
    }

    fn start_decode(&mut self) {
        let Some(source) = self.images.get(self.index).and_then(Source::resolved) else {
            return;
        };
        if !self.decode_sender.as_ref().is_some_and(|tx| {
            tx.send(DecodeRequest::Display(self.generation, source))
                .is_ok()
        }) {
            self.load_started = None;
            self.load_error =
                Some(super::text("原图解码线程不可用", "Image decoder unavailable").into());
        }
    }

    fn predicted_page(&self) -> Option<&ViewerImage> {
        self.images
            .get(self.index.checked_add_signed(self.direction)?)
    }

    fn warm_next(&self) {
        if self.load_started.is_some() || self.load_error.is_some() {
            return;
        }
        if let (Some(tx), Some(source)) = (
            &self.decode_sender,
            self.predicted_page().and_then(Source::resolved),
        ) {
            let _ = tx.send(DecodeRequest::Warm(source));
        }
    }

    fn navigate(&mut self, delta: isize) {
        if self.images.is_empty() {
            return;
        }
        let requested = self.index as isize + delta;
        if requested < 0 || requested >= self.images.len() as isize {
            if delta > 0 && !self.page_request_pending {
                self.page_request_pending = true;
                if let Some(current) = self.images.get(self.index) {
                    println!(
                        "{}",
                        serde_json::json!({
                            "event": "navigate",
                            "direction": 1,
                            "imageId": current.image_id,
                        })
                    );
                    let _ = io::stdout().flush();
                }
            }
            return;
        }
        let next = requested as usize;
        if next != self.index {
            self.direction = delta.signum();
            self.index = next;
            self.load_current();
        }
    }

    fn zoom(&mut self, factor: f32) {
        let Some(gpu) = &mut self.gpu else {
            return;
        };
        let old_scale = gpu.uniform.scale;
        let next_scale = (old_scale * factor).clamp(0.25, 16.0);
        if (old_scale - next_scale).abs() < f32::EPSILON {
            return;
        }
        let point = [
            self.cursor.x as f32 - gpu.canvas_origin[0] - gpu.uniform.viewport[0] * 0.5,
            self.cursor.y as f32 - gpu.canvas_origin[1] - gpu.uniform.viewport[1] * 0.5,
        ];
        let ratio = next_scale / old_scale;
        gpu.uniform.offset = [
            point[0] - (point[0] - gpu.uniform.offset[0]) * ratio,
            point[1] - (point[1] - gpu.uniform.offset[1]) * ratio,
        ];
        gpu.uniform.scale = next_scale;
        gpu.uniform.offset = constrained_offset(gpu.uniform, gpu.uniform.offset);
        self.request_redraw();
    }

    fn set_scale(&mut self, scale: f32) {
        let Some(gpu) = &mut self.gpu else {
            return;
        };
        gpu.uniform.scale = scale.clamp(0.25, 16.0);
        gpu.uniform.offset = constrained_offset(gpu.uniform, gpu.uniform.offset);
        self.request_redraw();
    }

    fn rotate_counterclockwise(&mut self) {
        if let Some(gpu) = &mut self.gpu {
            gpu.uniform.rotation_quarters = (gpu.uniform.rotation_quarters + 3.0) % 4.0;
        }
        self.constrain();
    }

    fn rotate_clockwise(&mut self) {
        if let Some(gpu) = &mut self.gpu {
            gpu.uniform.rotation_quarters = (gpu.uniform.rotation_quarters + 1.0) % 4.0;
        }
        self.constrain();
    }

    fn resize_target(&self, maximized: bool) -> Option<ResizeDirection> {
        if maximized || self.context_menu_position.is_some() || self.drag_origin.is_some() {
            return None;
        }
        let config = &self.gpu.as_ref()?.config;
        resize_direction(PhysicalSize::new(config.width, config.height), self.cursor)
    }

    fn cursor_in_canvas(&self) -> bool {
        self.gpu.as_ref().is_some_and(|gpu| {
            let x = self.cursor.x as f32;
            let y = self.cursor.y as f32;
            x >= gpu.canvas_origin[0]
                && x <= gpu.canvas_origin[0] + gpu.uniform.viewport[0]
                && y >= gpu.canvas_origin[1]
                && y <= gpu.canvas_origin[1] + gpu.uniform.viewport[1]
        })
    }

    fn apply_interface_actions(&mut self, event_loop: &ActiveEventLoop, actions: InterfaceActions) {
        if actions.close {
            event_loop.exit();
            return;
        }
        if let Some(window) = &self.window {
            if actions.minimize {
                window.set_minimized(true);
            }
            if actions.maximize {
                window.set_maximized(!window.is_maximized());
            }
            if actions.drag_window {
                let _ = window.drag_window();
            }
        }
        if actions.previous {
            self.navigate(-1);
        }
        if actions.next {
            self.navigate(1);
        }
        if actions.zoom_in {
            self.zoom(1.12);
        }
        if actions.zoom_out {
            self.zoom(0.89);
        }
        if let Some(scale) = actions.set_scale {
            self.set_scale(scale);
        }
        if actions.zoom_actual_pixels {
            self.toggle_actual_pixel_scale();
        }
        if actions.toggle_animation_play {
            self.toggle_animation_play();
        }
        if actions.reset {
            self.reset_view();
        }
        if actions.rotate_counterclockwise {
            self.rotate_counterclockwise();
        }
        if actions.rotate_clockwise {
            self.rotate_clockwise();
        }
        if actions.toggle_flip_x {
            self.toggle_flip_x();
        }
        if actions.toggle_grayscale {
            self.toggle_grayscale();
        }
        if actions.toggle_always_on_top {
            self.toggle_always_on_top();
        }
        if actions.toggle_favorite {
            self.toggle_current_favorite();
        }
        if let Some(rating) = actions.set_rating {
            self.set_current_rating(rating);
        }
        if actions.toggle_info {
            self.info_visible = !self.info_visible;
            if let Some(dir) = std::env::var_os(super::sidebar::DATA_DIR) {
                if let Err(error) =
                    super::sidebar::save(std::path::Path::new(&dir), self.info_visible)
                {
                    eprintln!("failed to save viewer sidebar state: {error}");
                }
            }
            self.sidebar_tick = Some(Instant::now());
        }
        if let Some(action) = actions.context_action {
            self.run_context_action(action);
            self.context_menu_position = None;
        } else if actions.close_context_menu {
            self.context_menu_position = None;
        }
        self.request_redraw();
    }

    fn run_context_action(&mut self, action: ContextAction) {
        let Some(image) = self.images.get(self.index) else {
            return;
        };
        match action {
            ContextAction::CopyName => self.egui_context.copy_text(image.display_name.clone()),
            ContextAction::CopyPath => {
                if let Some(path) = &image.path {
                    self.egui_context.copy_text(path.display().to_string());
                }
            }
            ContextAction::Reveal => {
                if let Some(path) = &image.path {
                    let path = path.clone();
                    let _ = thread::Builder::new()
                        .name("tagger-native-viewer-reveal".into())
                        .spawn(move || {
                            if let Err(error) = tauri_plugin_opener::reveal_item_in_dir(path) {
                                eprintln!("native viewer reveal failed: {error}");
                            }
                        });
                }
            }
            ContextAction::OpenWith => {
                if let Some(path) = &image.path {
                    let path = path.clone();
                    let _ = thread::Builder::new()
                        .name("tagger-native-viewer-open-with".into())
                        .spawn(move || {
                            #[cfg(target_os = "windows")]
                            let result = std::process::Command::new("rundll32.exe")
                                .arg("shell32.dll,OpenAs_RunDLL")
                                .arg(path)
                                .spawn()
                                .map(|_| ());
                            #[cfg(not(target_os = "windows"))]
                            let result = tauri_plugin_opener::open_path(path, None::<&str>);
                            if let Err(error) = result {
                                eprintln!("native viewer open-with failed: {error}");
                            }
                        });
                }
            }
            ContextAction::ToggleFlipX => self.toggle_flip_x(),
            ContextAction::ToggleGrayscale => self.toggle_grayscale(),
            ContextAction::ToggleAlwaysOnTop => self.toggle_always_on_top(),
            ContextAction::ToggleFavorite => self.toggle_current_favorite(),
            ContextAction::OpenCollection(collection_id) => {
                println!(
                    "{}",
                    serde_json::json!({
                        "event": "openCollection",
                        "collectionId": collection_id,
                    })
                );
                let _ = io::stdout().flush();
            }
        }
    }
}

impl ApplicationHandler<ViewerEvent> for ViewerApp {
    fn exiting(&mut self, _event_loop: &ActiveEventLoop) {
        self.decode_sender.take();
        if let Some(thread) = self.decode_thread.take() {
            let _ = thread.join();
        }
        // egui-winit's Wayland clipboard worker owns proxies tied to the event
        // loop display. Stop it before winit destroys that display.
        self.egui_state.take();
        // EGL/Vulkan surfaces must be destroyed while the Wayland window is still alive.
        self.gpu.take();
        self.window.take();
    }

    fn resumed(&mut self, event_loop: &ActiveEventLoop) {
        if self.window.is_some() {
            return;
        }
        let window_icon = image::load_from_memory(include_bytes!("../../icons/128x128.png"))
            .ok()
            .and_then(|image| {
                let rgba = image.into_rgba8();
                let (width, height) = rgba.dimensions();
                Icon::from_rgba(rgba.into_raw(), width, height).ok()
            });
        let attributes = WindowAttributes::default()
            .with_title("ALICE")
            .with_window_icon(window_icon)
            .with_decorations(false);
        let attributes = match self.bounds.take() {
            Some(bounds) => attributes
                .with_position(bounds.position)
                .with_inner_size(bounds.size)
                .with_min_inner_size(bounds.minimum),
            None => attributes
                .with_inner_size(LogicalSize::new(1280.0, 800.0))
                .with_min_inner_size(LogicalSize::new(640.0, 420.0)),
        };
        let window = match event_loop.create_window(attributes) {
            Ok(window) => Arc::new(window),
            Err(error) => {
                eprintln!("native viewer window creation failed: {error}");
                event_loop.exit();
                return;
            }
        };
        let gpu_started = Instant::now();
        match pollster::block_on(GpuState::new(Arc::clone(&window))) {
            Ok(mut gpu) => {
                let pixels_per_point = window.scale_factor() as f32;
                gpu.resize(window.inner_size(), pixels_per_point, self.info_fraction);
                let egui_state = egui_winit::State::new(
                    self.egui_context.clone(),
                    egui::ViewportId::ROOT,
                    window.as_ref(),
                    Some(pixels_per_point),
                    window.theme(),
                    Some(gpu.device.limits().max_texture_dimension_2d as usize),
                );
                let (tx, rx) = mpsc::channel();
                let proxy = self.proxy.clone();
                let uploader = Arc::clone(&gpu.uploader);
                self.decode_thread = thread::Builder::new()
                    .name("tagger-native-image-decode".into())
                    .spawn(move || {
                        run_decoder(
                            rx,
                            |rgba| uploader.upload(rgba, None),
                            |event| proxy.send_event(event).is_ok(),
                        )
                    })
                    .ok();
                self.decode_sender = Some(tx);
                self.gpu = Some(gpu);
                self.egui_state = Some(egui_state);
                self.window = Some(window);
                eprintln!(
                    "native viewer GPU ready: elapsed_ms={}",
                    gpu_started.elapsed().as_millis()
                );
                println!(r#"{{"ready":true}}"#);
                let _ = io::stdout().flush();
                if !self.images.is_empty() {
                    self.load_current();
                }
            }
            Err(error) => {
                eprintln!("native viewer GPU initialization failed: {error}");
                event_loop.exit();
            }
        }
    }

    fn user_event(&mut self, event_loop: &ActiveEventLoop, event: ViewerEvent) {
        match event {
            ViewerEvent::Command(ViewerCommand::Open {
                images,
                active_image_id,
                theme,
                accent_palette,
            }) => {
                if self.theme != theme || self.accent_palette != accent_palette {
                    self.theme = theme;
                    self.accent_palette = accent_palette;
                    apply_theme(&self.egui_context, theme, accent_palette);
                    if let Some(gpu) = &mut self.gpu {
                        gpu.clear_color = viewer_palette(theme, accent_palette).canvas;
                    }
                }
                self.page_request_pending = false;
                self.previews.clear();
                self.direction = 1;
                self.index = images
                    .iter()
                    .position(|image| image.image_id == active_image_id)
                    .unwrap_or(0);
                self.images = images;
                if self.window.is_some() {
                    self.load_current();
                }
            }
            ViewerEvent::Command(ViewerCommand::Resolve { image }) => {
                self.pending_resolutions.remove(&image.image_id);
                let is_current = self
                    .images
                    .get(self.index)
                    .is_some_and(|current| current.image_id == image.image_id);
                if let Some(summary) = self
                    .images
                    .iter_mut()
                    .find(|summary| summary.image_id == image.image_id)
                {
                    summary.path = Some(image.path);
                    summary.expected_file_size = Some(image.expected_file_size);
                    summary.pixel_format = image.pixel_format;
                    summary.collections = image.collections;
                    summary.tags = image.tags;
                }
                if is_current {
                    // Resolution is not a page turn: preserve any zoom or rotation
                    // the user applied to the preview while the host was busy.
                    self.start_decode();
                    self.request_redraw();
                } else if self
                    .predicted_page()
                    .is_some_and(|next| next.image_id == image.image_id)
                {
                    self.warm_next();
                }
            }
            ViewerEvent::Command(ViewerCommand::ResolveFailed { image_id }) => {
                self.pending_resolutions.remove(&image_id);
                if self
                    .images
                    .get(self.index)
                    .is_some_and(|item| item.image_id == image_id)
                {
                    self.load_started = None;
                    self.load_error = Some(
                        super::text(
                            "原图不可用，请检查文件是否已移动或修改",
                            "Image unavailable. Check whether the file was moved or changed.",
                        )
                        .into(),
                    );
                    self.request_redraw();
                }
            }
            ViewerEvent::Command(ViewerCommand::Preview { image_id, data_url }) => {
                if let Some(entry) = self.previews.get_mut(&image_id) {
                    *entry = data_url;
                    if self.load_started.is_some()
                        && self
                            .images
                            .get(self.index)
                            .is_some_and(|item| item.image_id == image_id)
                    {
                        self.show_preview();
                    }
                }
            }
            ViewerEvent::Command(ViewerCommand::Theme {
                theme,
                accent_palette,
            }) => {
                self.theme = theme;
                self.accent_palette = accent_palette;
                apply_theme(&self.egui_context, theme, accent_palette);
                if let Some(gpu) = &mut self.gpu {
                    gpu.clear_color = viewer_palette(theme, accent_palette).canvas;
                }
                self.request_redraw();
            }
            ViewerEvent::Command(ViewerCommand::Close) => event_loop.exit(),
            ViewerEvent::Decoded {
                generation,
                image_id,
                frame,
                animation,
                decode_millis,
                upload_millis,
            } => {
                if generation != self.generation {
                    return;
                }
                let [width, height] = frame.size;
                let Some(gpu) = &mut self.gpu else { return };
                gpu.present(frame);
                self.animation_frames = animation;
                self.animation_index = 0;
                self.animation_paused = false;
                self.animation_next_tick = if self.animation_frames.len() > 1 {
                    Some(Instant::now() + self.animation_frames[0].1)
                } else {
                    None
                };
                self.load_error = None;
                let total_millis = self
                    .load_started
                    .take()
                    .map(|started| started.elapsed().as_millis())
                    .unwrap_or_default();
                eprintln!("native viewer original ready: id={image_id} size={width}x{height} decode_ms={decode_millis} upload_ms={upload_millis} total_ms={total_millis}");
                self.warm_next();
                self.request_redraw();
            }
            ViewerEvent::DecodeFailed {
                generation,
                image_id,
                message,
            } => {
                if generation == self.generation {
                    self.load_started = None;
                    self.load_error = Some(format!(
                        "{}: {message}",
                        super::text("原图加载失败", "Could not load image")
                    ));
                    if let Some(window) = &self.window {
                        eprintln!("native viewer failed to decode {image_id}: {message}");
                        window.set_title("ALICE - Error");
                        window.request_redraw();
                    }
                }
            }
        }
    }

    fn window_event(
        &mut self,
        event_loop: &ActiveEventLoop,
        _window_id: WindowId,
        event: WindowEvent,
    ) {
        let Some(window) = self.window.as_ref().cloned() else {
            return;
        };
        let event_response = self
            .egui_state
            .as_mut()
            .map(|state| state.on_window_event(window.as_ref(), &event));
        if event_response.is_some_and(|response| response.repaint) {
            window.request_redraw();
        }
        let consumed = event_response.is_some_and(|response| response.consumed);

        match event {
            WindowEvent::CloseRequested => event_loop.exit(),
            WindowEvent::Resized(size) => {
                if let Some(gpu) = &mut self.gpu {
                    gpu.resize(size, window.scale_factor() as f32, self.info_fraction);
                }
                self.constrain();
                self.request_redraw();
            }
            WindowEvent::ScaleFactorChanged { .. } => {
                if let Some(gpu) = &mut self.gpu {
                    gpu.resize(
                        window.inner_size(),
                        window.scale_factor() as f32,
                        self.info_fraction,
                    );
                }
                self.constrain();
                self.request_redraw();
            }
            WindowEvent::RedrawRequested => {
                let Some(egui_state) = &mut self.egui_state else {
                    return;
                };
                let raw_input = egui_state.take_egui_input(window.as_ref());
                let scale = self.gpu.as_ref().map_or(1.0, |gpu| gpu.uniform.scale);
                if let Some(last_tick) = self.sidebar_tick {
                    let now = Instant::now();
                    self.info_fraction = advance_sidebar(
                        self.info_fraction,
                        self.info_visible,
                        now.duration_since(last_tick).as_secs_f32(),
                    );
                    if let Some(gpu) = &mut self.gpu {
                        gpu.update_viewport(window.scale_factor() as f32, self.info_fraction);
                    }
                    self.constrain();
                    let target = if self.info_visible { 1.0 } else { 0.0 };
                    self.sidebar_tick = (self.info_fraction != target).then_some(now);
                    if self.sidebar_tick.is_some() {
                        window.request_redraw();
                    }
                }
                let maximized = window.is_maximized();
                let view_flags = ViewerViewFlags {
                    flip_x: self
                        .gpu
                        .as_ref()
                        .is_some_and(|gpu| gpu.uniform.flip_x < 0.0),
                    grayscale: self
                        .gpu
                        .as_ref()
                        .is_some_and(|gpu| gpu.uniform.grayscale > 0.5),
                    always_on_top: self.always_on_top,
                    animated: self.animation_frames.len() > 1,
                    animation_paused: self.animation_paused,
                    animation_frame_index: self.animation_index,
                    animation_frame_count: self.animation_frames.len(),
                    actual_pixel_scale: self
                        .gpu
                        .as_ref()
                        .map_or(1.0, |gpu| actual_pixel_scale(gpu.uniform)),
                };
                let mut actions = InterfaceActions::default();
                super::fonts::ensure_fonts_safe_for_frame(&self.egui_context, &raw_input);
                let output = self.egui_context.run(raw_input, |context| {
                    actions = draw_interface(
                        context,
                        self.images.get(self.index),
                        self.index,
                        self.images.len(),
                        scale,
                        self.info_visible,
                        maximized,
                        self.load_error.as_deref(),
                        self.theme,
                        self.accent_palette,
                        self.info_fraction,
                        self.context_menu_position,
                        view_flags,
                    );
                    if let Some(started) = self.load_started {
                        let elapsed = started.elapsed().as_secs_f32();
                        if elapsed >= 0.12
                            || self.gpu.as_ref().is_some_and(|gpu| gpu.tiles.is_empty())
                        {
                            super::ui::draw_loading(
                                context,
                                viewer_palette(self.theme, self.accent_palette),
                                elapsed,
                            );
                        }
                        context.request_repaint();
                    }
                    // Set this last so egui-winit also restores the widget cursor off the border.
                    if let Some(direction) = self.resize_target(maximized) {
                        context.set_cursor_icon(resize_cursor(direction));
                    }
                });
                if output
                    .viewport_output
                    .get(&egui::ViewportId::ROOT)
                    .is_some_and(|viewport| viewport.repaint_delay.is_zero())
                {
                    // egui smooths wheel deltas over subsequent frames. Keep
                    // those frames running even after the mouse stops moving.
                    window.request_redraw();
                }
                self.egui_state
                    .as_mut()
                    .expect("egui state remains initialized")
                    .handle_platform_output(window.as_ref(), output.platform_output);
                let paint_jobs = self
                    .egui_context
                    .tessellate(output.shapes, output.pixels_per_point);
                self.apply_interface_actions(event_loop, actions);
                if let Some(gpu) = &mut self.gpu {
                    match gpu.render(&paint_jobs, output.textures_delta, output.pixels_per_point) {
                        Ok(()) => {}
                        Err(wgpu::SurfaceError::Lost | wgpu::SurfaceError::Outdated) => gpu.resize(
                            PhysicalSize::new(gpu.config.width, gpu.config.height),
                            window.scale_factor() as f32,
                            self.info_fraction,
                        ),
                        Err(wgpu::SurfaceError::OutOfMemory) => event_loop.exit(),
                        Err(wgpu::SurfaceError::Timeout | wgpu::SurfaceError::Other) => {}
                    }
                }
            }
            WindowEvent::CursorMoved { position, .. } => {
                self.cursor = position;
                if let Some((origin, base)) = self.drag_origin {
                    if let Some(gpu) = &mut self.gpu {
                        let candidate = [
                            base[0] + (position.x - origin.x) as f32,
                            base[1] + (position.y - origin.y) as f32,
                        ];
                        gpu.uniform.offset = constrained_offset(gpu.uniform, candidate);
                        self.request_redraw();
                    }
                }
            }
            WindowEvent::MouseInput {
                state,
                button: MouseButton::Left,
                ..
            } => {
                if state == ElementState::Pressed {
                    if self.context_menu_position.is_some() {
                        return;
                    }
                    if let Some(direction) = self.resize_target(window.is_maximized()) {
                        let _ = window.drag_resize_window(direction);
                        return;
                    }
                    if self.cursor_in_canvas() {
                        let base = self
                            .gpu
                            .as_ref()
                            .map(|gpu| gpu.uniform.offset)
                            .unwrap_or([0.0; 2]);
                        self.drag_origin = Some((self.cursor, base));
                    }
                } else {
                    self.drag_origin = None;
                }
            }
            WindowEvent::MouseInput {
                state: ElementState::Pressed,
                button: MouseButton::Right,
                ..
            } => {
                let scale_factor = window.scale_factor();
                let scale = scale_factor as f32;
                let logical_size = window.inner_size().to_logical::<f32>(scale_factor);
                let body_top = TOP_CHROME_HEIGHT;
                // Keep context actions available from the image and details
                // surfaces. Header controls retain their own interaction.
                let in_body = self.cursor_in_canvas() || self.cursor.y as f32 / scale >= body_top;
                if in_body {
                    self.drag_origin = None;
                    let menu_width = 220.0;
                    let menu_height = 7.0 * 32.0 + 16.0;
                    let x = (self.cursor.x as f32 / scale)
                        .clamp(8.0, (logical_size.width - menu_width - 8.0).max(8.0));
                    let y = (self.cursor.y as f32 / scale).clamp(
                        body_top + 4.0,
                        (logical_size.height - menu_height - 8.0).max(body_top + 4.0),
                    );
                    self.context_menu_position = Some(egui::pos2(x, y));
                    self.request_redraw();
                } else {
                    self.context_menu_position = None;
                }
            }
            WindowEvent::MouseWheel { delta, .. } if self.cursor_in_canvas() => {
                let vertical = match delta {
                    MouseScrollDelta::LineDelta(_, y) => y,
                    MouseScrollDelta::PixelDelta(position) => position.y as f32 / 40.0,
                };
                self.zoom(if vertical > 0.0 { 1.12 } else { 0.89 });
            }
            // Selectable labels do not take keyboard focus. Their keys have
            // already reached egui above; let Escape clear the selection and
            // arrows adjust it before enabling viewer shortcuts again.
            WindowEvent::KeyboardInput {
                event:
                    KeyEvent {
                        logical_key,
                        state: ElementState::Pressed,
                        repeat: false,
                        ..
                    },
                ..
            } if !consumed
                && !egui::text_selection::LabelSelectionState::load(&self.egui_context)
                    .has_selection() =>
            {
                match logical_key.as_ref() {
                    Key::Named(NamedKey::Escape) if self.context_menu_position.is_some() => {
                        self.context_menu_position = None;
                        self.request_redraw();
                    }
                    Key::Named(NamedKey::Escape) => event_loop.exit(),
                    Key::Named(NamedKey::ArrowLeft) => self.navigate(-1),
                    Key::Named(NamedKey::ArrowRight) => self.navigate(1),
                    Key::Character("+") | Key::Character("=") => self.zoom(1.12),
                    Key::Character("-") => self.zoom(0.89),
                    Key::Character("0") => {
                        self.reset_view();
                        self.request_redraw();
                    }
                    Key::Character("a") | Key::Character("A") => self.toggle_actual_pixel_scale(),
                    Key::Named(NamedKey::Space) => self.toggle_animation_play(),
                    Key::Character("[") => self.step_animation_frame(-1),
                    Key::Character("]") => self.step_animation_frame(1),
                    Key::Character("r") | Key::Character("R") => {
                        self.rotate_counterclockwise();
                        self.request_redraw();
                    }
                    Key::Character("e") | Key::Character("E") => {
                        self.rotate_clockwise();
                        self.request_redraw();
                    }
                    Key::Character("h") | Key::Character("H") => self.toggle_flip_x(),
                    Key::Character("g") | Key::Character("G") => self.toggle_grayscale(),
                    Key::Character("p") | Key::Character("P") => self.toggle_always_on_top(),
                    Key::Character("f") | Key::Character("F") => self.toggle_current_favorite(),
                    Key::Character("1") => self.set_current_rating(
                        if self.images.get(self.index).and_then(|v| v.rating) == Some(1) {
                            None
                        } else {
                            Some(1)
                        },
                    ),
                    Key::Character("2") => self.set_current_rating(
                        if self.images.get(self.index).and_then(|v| v.rating) == Some(2) {
                            None
                        } else {
                            Some(2)
                        },
                    ),
                    Key::Character("3") => self.set_current_rating(
                        if self.images.get(self.index).and_then(|v| v.rating) == Some(3) {
                            None
                        } else {
                            Some(3)
                        },
                    ),
                    Key::Character("4") => self.set_current_rating(
                        if self.images.get(self.index).and_then(|v| v.rating) == Some(4) {
                            None
                        } else {
                            Some(4)
                        },
                    ),
                    Key::Character("5") => self.set_current_rating(
                        if self.images.get(self.index).and_then(|v| v.rating) == Some(5) {
                            None
                        } else {
                            Some(5)
                        },
                    ),
                    _ => {}
                }
            }
            _ => {}
        }
    }

    fn about_to_wait(&mut self, event_loop: &ActiveEventLoop) {
        if self.animation_paused || self.animation_frames.len() <= 1 {
            event_loop.set_control_flow(ControlFlow::Wait);
            return;
        }
        let Some(next_tick) = self.animation_next_tick else {
            event_loop.set_control_flow(ControlFlow::Wait);
            return;
        };
        let now = Instant::now();
        if now >= next_tick {
            self.animation_index = (self.animation_index + 1) % self.animation_frames.len();
            let (frame, delay) = &self.animation_frames[self.animation_index];
            if let Some(gpu) = &mut self.gpu {
                gpu.present(frame.clone());
            }
            let scheduled = now + *delay;
            self.animation_next_tick = Some(scheduled);
            self.request_redraw();
            event_loop.set_control_flow(ControlFlow::WaitUntil(scheduled));
        } else {
            event_loop.set_control_flow(ControlFlow::WaitUntil(next_tick));
        }
    }
}

#[test]
fn sidebar_tracks_elapsed_time_and_reverses_without_jumping() {
    let halfway = advance_sidebar(1.0, false, 0.075);
    assert_eq!(halfway, 0.5);
    assert_eq!(advance_sidebar(halfway, true, 0.075), 1.0);
    assert_eq!(advance_sidebar(halfway, false, 0.075), 0.0);
    assert_eq!(advance_sidebar(0.0, true, 0.3), 1.0);
    assert_eq!(advance_sidebar(1.0, false, 0.3), 0.0);
}
