use super::mipmap::{self, Mipmaps};
use super::theme::viewer_palette;
use super::{ViewerAccentPalette, ViewerTheme, TOP_CHROME_HEIGHT};
use bytemuck::{Pod, Zeroable};
use std::{sync::Arc, time::Instant};
use wgpu::util::DeviceExt;
use winit::{dpi::PhysicalSize, window::Window};

pub(super) const SHADER: &str = r#"
struct ViewUniform {
    viewport: vec2<f32>,
    image_size: vec2<f32>,
    offset: vec2<f32>,
    scale: f32,
    rotation_quarters: f32,
    flip_x: f32,
    grayscale: f32,
};

struct TileUniform {
    origin: vec2<f32>,
    size: vec2<f32>,
};

@group(0) @binding(0) var image_texture: texture_2d<f32>;
@group(0) @binding(1) var image_sampler: sampler;
@group(0) @binding(2) var<uniform> view: ViewUniform;
@group(0) @binding(3) var<uniform> tile: TileUniform;

struct VertexOutput {
    @builtin(position) position: vec4<f32>,
    @location(0) uv: vec2<f32>,
};

@vertex
fn vertex_main(@builtin(vertex_index) vertex_index: u32) -> VertexOutput {
    var uvs = array<vec2<f32>, 6>(
        vec2(0.0, 0.0), vec2(1.0, 0.0), vec2(0.0, 1.0),
        vec2(0.0, 1.0), vec2(1.0, 0.0), vec2(1.0, 1.0)
    );
    let uv = uvs[vertex_index];
    let angle = view.rotation_quarters * 1.57079632679;
    let rotated_size = select(view.image_size, view.image_size.yx, i32(view.rotation_quarters) % 2 != 0);
    let fit = min(1.0, min(view.viewport.x * 0.92 / rotated_size.x, view.viewport.y * 0.92 / rotated_size.y));
    let image_local = tile.origin + uv * tile.size - view.image_size * 0.5;
    let scaled_local = image_local * fit * view.scale;
    let rotated = vec2(
        scaled_local.x * cos(angle) - scaled_local.y * sin(angle),
        scaled_local.x * sin(angle) + scaled_local.y * cos(angle)
    );
    let flipped = vec2(rotated.x * view.flip_x, rotated.y);
    let pixel_position = flipped + view.offset;
    var output: VertexOutput;
    output.position = vec4(pixel_position.x * 2.0 / view.viewport.x, -pixel_position.y * 2.0 / view.viewport.y, 0.0, 1.0);
    output.uv = uv;
    return output;
}

@fragment
fn fragment_main(input: VertexOutput) -> @location(0) vec4<f32> {
    let color = textureSample(image_texture, image_sampler, input.uv);
    let luma = dot(color.rgb, vec3<f32>(0.2126, 0.7152, 0.0722));
    return vec4<f32>(mix(color.rgb, vec3<f32>(luma), view.grayscale), color.a);
}
"#;

#[repr(C)]
#[derive(Clone, Copy, Pod, Zeroable)]
pub(super) struct ViewUniform {
    pub(super) viewport: [f32; 2],
    pub(super) image_size: [f32; 2],
    pub(super) offset: [f32; 2],
    pub(super) scale: f32,
    pub(super) rotation_quarters: f32,
    pub(super) flip_x: f32,
    pub(super) grayscale: f32,
}

#[repr(C)]
#[derive(Clone, Copy, Pod, Zeroable)]
pub(super) struct TileUniform {
    origin: [f32; 2],
    size: [f32; 2],
}

#[derive(Clone)]
pub(super) struct Frame {
    pub(super) size: [u32; 2],
    tiles: Arc<Vec<wgpu::BindGroup>>,
}

// Resource creation can run on the decoder thread. Only the window thread
// publishes a complete frame and writes the live viewport transform.
pub(super) struct Uploader {
    device: wgpu::Device,
    queue: wgpu::Queue,
    bind_group_layout: wgpu::BindGroupLayout,
    uniform_buffer: wgpu::Buffer,
    mipmaps: Mipmaps,
}

pub(super) struct GpuState {
    pub(super) surface: wgpu::Surface<'static>,
    pub(super) device: wgpu::Device,
    pub(super) queue: wgpu::Queue,
    pub(super) config: wgpu::SurfaceConfiguration,
    pub(super) pipeline: wgpu::RenderPipeline,
    pub(super) uploader: Arc<Uploader>,
    pub(super) tiles: Arc<Vec<wgpu::BindGroup>>,
    pub(super) uniform: ViewUniform,
    uniform_buffer: wgpu::Buffer,
    pub(super) canvas_origin: [f32; 2],
    pub(super) egui_renderer: egui_wgpu::Renderer,
    pub(super) clear_color: wgpu::Color,
}

impl GpuState {
    pub(super) async fn new(window: Arc<Window>) -> Result<Self, String> {
        let startup = Instant::now();
        let size = window.inner_size();
        #[allow(unused_mut)]
        let mut instance_descriptor = wgpu::InstanceDescriptor::default();
        #[cfg(target_os = "windows")]
        {
            instance_descriptor.backends = wgpu::Backends::DX12;
            // Debug-layer startup dominates the viewer's first visible frame. Keep it opt-in
            // through WGPU_DEBUG/WGPU_VALIDATION, as in release builds.
            instance_descriptor.flags = wgpu::InstanceFlags::empty();
        }
        let instance = wgpu::Instance::new(&instance_descriptor.with_env());
        let surface = instance
            .create_surface(window)
            .map_err(|error| error.to_string())?;
        let adapter = instance
            .request_adapter(&wgpu::RequestAdapterOptions {
                power_preference: wgpu::PowerPreference::HighPerformance,
                compatible_surface: Some(&surface),
                force_fallback_adapter: false,
            })
            .await
            .ok_or_else(|| "no compatible graphics adapter is available".to_string())?;
        let adapter_info = adapter.get_info();
        eprintln!(
            "native viewer adapter ready: name={} backend={:?} device_type={:?} elapsed_ms={}",
            adapter_info.name,
            adapter_info.backend,
            adapter_info.device_type,
            startup.elapsed().as_millis()
        );
        let (device, queue) = adapter
            .request_device(&wgpu::DeviceDescriptor::default(), None)
            .await
            .map_err(|error| error.to_string())?;
        eprintln!(
            "native viewer device ready: elapsed_ms={}",
            startup.elapsed().as_millis()
        );
        let capabilities = surface.get_capabilities(&adapter);
        let format = capabilities
            .formats
            .iter()
            .copied()
            .find(wgpu::TextureFormat::is_srgb)
            .or_else(|| capabilities.formats.first().copied())
            .ok_or_else(|| "the graphics surface exposes no texture format".to_string())?;
        let present_mode = wgpu::PresentMode::Fifo;
        let config = wgpu::SurfaceConfiguration {
            usage: wgpu::TextureUsages::RENDER_ATTACHMENT,
            format,
            width: size.width.max(1),
            height: size.height.max(1),
            present_mode,
            alpha_mode: capabilities.alpha_modes[0],
            view_formats: vec![],
            desired_maximum_frame_latency: 2,
        };
        surface.configure(&device, &config);
        let bind_group_layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("native viewer bindings"),
            entries: &[
                wgpu::BindGroupLayoutEntry {
                    binding: 0,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Float { filterable: true },
                        view_dimension: wgpu::TextureViewDimension::D2,
                        multisampled: false,
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 1,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Sampler(wgpu::SamplerBindingType::Filtering),
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 2,
                    visibility: wgpu::ShaderStages::VERTEX_FRAGMENT,
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Uniform,
                        has_dynamic_offset: false,
                        min_binding_size: None,
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 3,
                    visibility: wgpu::ShaderStages::VERTEX,
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Uniform,
                        has_dynamic_offset: false,
                        min_binding_size: None,
                    },
                    count: None,
                },
            ],
        });
        let shader = device.create_shader_module(wgpu::ShaderModuleDescriptor {
            label: Some("native viewer shader"),
            source: wgpu::ShaderSource::Wgsl(SHADER.into()),
        });
        let pipeline_layout = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: Some("native viewer pipeline layout"),
            bind_group_layouts: &[&bind_group_layout],
            push_constant_ranges: &[],
        });
        let pipeline = device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
            label: Some("native viewer pipeline"),
            layout: Some(&pipeline_layout),
            vertex: wgpu::VertexState {
                module: &shader,
                entry_point: Some("vertex_main"),
                compilation_options: Default::default(),
                buffers: &[],
            },
            fragment: Some(wgpu::FragmentState {
                module: &shader,
                entry_point: Some("fragment_main"),
                compilation_options: Default::default(),
                targets: &[Some(wgpu::ColorTargetState {
                    format,
                    blend: Some(wgpu::BlendState::ALPHA_BLENDING),
                    write_mask: wgpu::ColorWrites::ALL,
                })],
            }),
            primitive: wgpu::PrimitiveState::default(),
            depth_stencil: None,
            multisample: wgpu::MultisampleState::default(),
            multiview: None,
            cache: None,
        });
        eprintln!(
            "native viewer pipeline ready: elapsed_ms={}",
            startup.elapsed().as_millis()
        );
        let uniform = ViewUniform {
            viewport: [config.width as f32, config.height as f32],
            image_size: [1.0, 1.0],
            offset: [0.0, 0.0],
            scale: 1.0,
            rotation_quarters: 0.0,
            flip_x: 1.0,
            grayscale: 0.0,
        };
        let uniform_buffer = device.create_buffer_init(&wgpu::util::BufferInitDescriptor {
            label: Some("native viewer view uniform"),
            contents: bytemuck::bytes_of(&uniform),
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
        });
        let egui_renderer = egui_wgpu::Renderer::new(&device, format, None, 1, false);
        eprintln!(
            "native viewer interface ready: elapsed_ms={}",
            startup.elapsed().as_millis()
        );
        Ok(Self {
            uploader: Arc::new(Uploader {
                device: device.clone(),
                queue: queue.clone(),
                bind_group_layout,
                uniform_buffer: uniform_buffer.clone(),
                mipmaps: Mipmaps::new(&device),
            }),
            surface,
            device,
            queue,
            config,
            pipeline,
            tiles: Arc::new(Vec::new()),
            uniform,
            uniform_buffer,
            canvas_origin: [0.0, 0.0],
            egui_renderer,
            clear_color: viewer_palette(ViewerTheme::Dark, ViewerAccentPalette::Gold).canvas,
        })
    }

    pub(super) fn resize(
        &mut self,
        size: PhysicalSize<u32>,
        pixels_per_point: f32,
        info_fraction: f32,
    ) {
        if size.width == 0 || size.height == 0 {
            return;
        }
        self.config.width = size.width;
        self.config.height = size.height;
        self.surface.configure(&self.device, &self.config);
        self.update_viewport(pixels_per_point, info_fraction);
    }

    // Sidebar animation changes the image viewport, not the swapchain.
    pub(super) fn update_viewport(&mut self, pixels_per_point: f32, info_fraction: f32) {
        let sidebar = super::SIDEBAR_WIDTH * info_fraction.clamp(0.0, 1.0) * pixels_per_point;
        let top = TOP_CHROME_HEIGHT * pixels_per_point;
        let bottom = 0.0;
        self.canvas_origin = [0.0, top];
        self.uniform.viewport = [
            (self.config.width as f32 - sidebar).max(1.0),
            (self.config.height as f32 - top - bottom).max(1.0),
        ];
    }

    pub(super) fn present(&mut self, frame: Frame) {
        self.uniform.image_size = frame.size.map(|v| v as f32);
        self.tiles = frame.tiles;
    }

    pub(super) fn clear_tiles(&mut self) {
        self.tiles = Arc::new(Vec::new());
    }
}

impl Uploader {
    pub(super) fn upload(&self, rgba: &image::RgbaImage, display_size: Option<[u32; 2]>) -> Frame {
        let (width, height) = rgba.dimensions();
        let tile_edge = self.device.limits().max_texture_dimension_2d.min(4_096);
        let sampler = self.device.create_sampler(&wgpu::SamplerDescriptor {
            label: Some("native viewer sampler"),
            mag_filter: wgpu::FilterMode::Linear,
            min_filter: wgpu::FilterMode::Linear,
            mipmap_filter: wgpu::FilterMode::Linear,
            ..Default::default()
        });
        let display_size = display_size.unwrap_or([width, height]);
        let mut tiles = Vec::new();
        let mut encoder = self
            .device
            .create_command_encoder(&wgpu::CommandEncoderDescriptor {
                label: Some("viewer image upload"),
            });
        for origin_y in (0..height).step_by(tile_edge as usize) {
            for origin_x in (0..width).step_by(tile_edge as usize) {
                let tile_width = tile_edge.min(width - origin_x);
                let tile_height = tile_edge.min(height - origin_y);
                let texture = self.device.create_texture(&wgpu::TextureDescriptor {
                    label: Some("native viewer image tile"),
                    size: wgpu::Extent3d {
                        width: tile_width,
                        height: tile_height,
                        depth_or_array_layers: 1,
                    },
                    mip_level_count: tile_width.max(tile_height).ilog2() + 1,
                    sample_count: 1,
                    dimension: wgpu::TextureDimension::D2,
                    format: mipmap::FORMAT,
                    usage: wgpu::TextureUsages::TEXTURE_BINDING
                        | wgpu::TextureUsages::COPY_DST
                        | wgpu::TextureUsages::RENDER_ATTACHMENT,
                    view_formats: &[],
                });
                let byte_offset = ((origin_y as usize * width as usize) + origin_x as usize) * 4;
                self.queue.write_texture(
                    wgpu::TexelCopyTextureInfo {
                        texture: &texture,
                        mip_level: 0,
                        origin: wgpu::Origin3d::ZERO,
                        aspect: wgpu::TextureAspect::All,
                    },
                    &rgba.as_raw()[byte_offset..],
                    wgpu::TexelCopyBufferLayout {
                        offset: 0,
                        bytes_per_row: Some(width * 4),
                        rows_per_image: Some(height),
                    },
                    wgpu::Extent3d {
                        width: tile_width,
                        height: tile_height,
                        depth_or_array_layers: 1,
                    },
                );
                self.mipmaps.generate(&self.device, &mut encoder, &texture);
                let view = texture.create_view(&Default::default());
                let scale_x = display_size[0] as f32 / width as f32;
                let scale_y = display_size[1] as f32 / height as f32;
                let tile_uniform = TileUniform {
                    origin: [origin_x as f32 * scale_x, origin_y as f32 * scale_y],
                    size: [tile_width as f32 * scale_x, tile_height as f32 * scale_y],
                };
                let tile_buffer =
                    self.device
                        .create_buffer_init(&wgpu::util::BufferInitDescriptor {
                            label: Some("native viewer tile uniform"),
                            contents: bytemuck::bytes_of(&tile_uniform),
                            usage: wgpu::BufferUsages::UNIFORM,
                        });
                tiles.push(self.device.create_bind_group(&wgpu::BindGroupDescriptor {
                    label: Some("native viewer tile bindings"),
                    layout: &self.bind_group_layout,
                    entries: &[
                        wgpu::BindGroupEntry {
                            binding: 0,
                            resource: wgpu::BindingResource::TextureView(&view),
                        },
                        wgpu::BindGroupEntry {
                            binding: 1,
                            resource: wgpu::BindingResource::Sampler(&sampler),
                        },
                        wgpu::BindGroupEntry {
                            binding: 2,
                            resource: self.uniform_buffer.as_entire_binding(),
                        },
                        wgpu::BindGroupEntry {
                            binding: 3,
                            resource: tile_buffer.as_entire_binding(),
                        },
                    ],
                }));
            }
        }
        self.queue.submit([encoder.finish()]);
        Frame {
            size: display_size,
            tiles: Arc::new(tiles),
        }
    }
}

impl GpuState {
    pub(super) fn render(
        &mut self,
        paint_jobs: &[egui::ClippedPrimitive],
        textures_delta: egui::TexturesDelta,
        pixels_per_point: f32,
    ) -> Result<(), wgpu::SurfaceError> {
        for (id, image_delta) in &textures_delta.set {
            self.egui_renderer
                .update_texture(&self.device, &self.queue, *id, image_delta);
        }
        self.queue
            .write_buffer(&self.uniform_buffer, 0, bytemuck::bytes_of(&self.uniform));
        let frame = self.surface.get_current_texture()?;
        let view = frame.texture.create_view(&Default::default());
        let mut encoder = self
            .device
            .create_command_encoder(&wgpu::CommandEncoderDescriptor {
                label: Some("native viewer frame"),
            });
        let screen = egui_wgpu::ScreenDescriptor {
            size_in_pixels: [self.config.width, self.config.height],
            pixels_per_point,
        };
        let callback_commands = self.egui_renderer.update_buffers(
            &self.device,
            &self.queue,
            &mut encoder,
            paint_jobs,
            &screen,
        );
        {
            let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
                label: Some("native viewer render pass"),
                color_attachments: &[Some(wgpu::RenderPassColorAttachment {
                    view: &view,
                    resolve_target: None,
                    ops: wgpu::Operations {
                        load: wgpu::LoadOp::Clear(self.clear_color),
                        store: wgpu::StoreOp::Store,
                    },
                })],
                depth_stencil_attachment: None,
                timestamp_writes: None,
                occlusion_query_set: None,
            });
            if !self.tiles.is_empty() {
                pass.set_viewport(
                    self.canvas_origin[0],
                    self.canvas_origin[1],
                    self.uniform.viewport[0],
                    self.uniform.viewport[1],
                    0.0,
                    1.0,
                );
                pass.set_pipeline(&self.pipeline);
                for bind_group in self.tiles.iter() {
                    pass.set_bind_group(0, bind_group, &[]);
                    pass.draw(0..6, 0..1);
                }
            }
        }
        {
            let pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
                label: Some("native viewer interface pass"),
                color_attachments: &[Some(wgpu::RenderPassColorAttachment {
                    view: &view,
                    resolve_target: None,
                    ops: wgpu::Operations {
                        load: wgpu::LoadOp::Load,
                        store: wgpu::StoreOp::Store,
                    },
                })],
                depth_stencil_attachment: None,
                timestamp_writes: None,
                occlusion_query_set: None,
            });
            self.egui_renderer
                .render(&mut pass.forget_lifetime(), paint_jobs, &screen);
        }
        self.queue
            .submit(callback_commands.into_iter().chain(Some(encoder.finish())));
        frame.present();
        for id in textures_delta.free {
            self.egui_renderer.free_texture(&id);
        }
        Ok(())
    }
}
