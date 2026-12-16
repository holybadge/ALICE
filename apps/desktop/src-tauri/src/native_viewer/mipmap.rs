pub(super) const FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::Rgba8UnormSrgb;

// A single-level source view makes textureLoad(..., 0) relative to the previous
// mip. The sRGB views decode/encode RGB so the average is in linear light.
const SHADER: &str = r#"
@group(0) @binding(0) var source: texture_2d<f32>;

@vertex
fn vertex(@builtin(vertex_index) index: u32) -> @builtin(position) vec4<f32> {
    let xy = vec2<f32>(f32(index & 1u), f32(index >> 1u));
    return vec4<f32>(xy * 4.0 - 1.0, 0.0, 1.0);
}

@fragment
fn downsample(@builtin(position) pos: vec4<f32>) -> @location(0) vec4<f32> {
    let size = textureDimensions(source);
    let dst = max(size / 2u, vec2<u32>(1u));
    // Use integer coverage in units of 1/dst, so an odd last row/column
    // participates and a one-pixel axis never reads outside the tile.
    let lo = vec2<u32>(pos.xy) * size;
    let hi = lo + size;
    let first = lo / dst;
    let end = (hi + dst - 1u) / dst;
    var sum = vec4<f32>(0.0);
    for (var y = first.y; y < end.y; y++) {
        for (var x = first.x; x < end.x; x++) {
            let p = vec2<u32>(x, y);
            let a = p * dst;
            let overlap = min(hi, a + dst) - max(lo, a);
            let color = textureLoad(source, p, 0);
            let weight = color.a * f32(overlap.x * overlap.y);
            sum += vec4<f32>(color.rgb, 1.0) * weight;
        }
    }
    // The viewer blends straight alpha. Invisible RGB must not bleed into edges.
    return vec4<f32>(sum.rgb / max(sum.a, 1e-8), sum.a / f32(size.x * size.y));
}
"#;

pub(super) struct Mipmaps {
    pipeline: wgpu::RenderPipeline,
    layout: wgpu::BindGroupLayout,
}

impl Mipmaps {
    pub(super) fn new(device: &wgpu::Device) -> Self {
        let shader = device.create_shader_module(wgpu::ShaderModuleDescriptor {
            label: Some("viewer area filter"),
            source: wgpu::ShaderSource::Wgsl(SHADER.into()),
        });
        let pipeline = device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
            label: Some("viewer tile mipmaps"),
            layout: None,
            vertex: wgpu::VertexState {
                module: &shader,
                entry_point: Some("vertex"),
                compilation_options: Default::default(),
                buffers: &[],
            },
            fragment: Some(wgpu::FragmentState {
                module: &shader,
                entry_point: Some("downsample"),
                compilation_options: Default::default(),
                targets: &[Some(FORMAT.into())],
            }),
            primitive: Default::default(),
            depth_stencil: None,
            multisample: Default::default(),
            multiview: None,
            cache: None,
        });
        let layout = pipeline.get_bind_group_layout(0);
        Self { pipeline, layout }
    }

    pub(super) fn generate(
        &self,
        device: &wgpu::Device,
        encoder: &mut wgpu::CommandEncoder,
        texture: &wgpu::Texture,
    ) {
        let level_view = |level| {
            texture.create_view(&wgpu::TextureViewDescriptor {
                base_mip_level: level,
                mip_level_count: Some(1),
                ..Default::default()
            })
        };
        let mut source = level_view(0);
        for level in 1..texture.mip_level_count() {
            let target = level_view(level);
            let bindings = device.create_bind_group(&wgpu::BindGroupDescriptor {
                label: Some("viewer mip source"),
                layout: &self.layout,
                entries: &[wgpu::BindGroupEntry {
                    binding: 0,
                    resource: wgpu::BindingResource::TextureView(&source),
                }],
            });
            let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
                label: Some("viewer mip downsample"),
                color_attachments: &[Some(wgpu::RenderPassColorAttachment {
                    view: &target,
                    resolve_target: None,
                    ops: wgpu::Operations {
                        load: wgpu::LoadOp::Clear(wgpu::Color::TRANSPARENT),
                        store: wgpu::StoreOp::Store,
                    },
                })],
                ..Default::default()
            });
            pass.set_pipeline(&self.pipeline);
            pass.set_bind_group(0, &bindings, &[]);
            pass.draw(0..3, 0..1);
            source = target;
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    #[ignore = "requires a wgpu adapter"]
    fn mipmap_gpu_coverage() {
        let instance = wgpu::Instance::new(&wgpu::InstanceDescriptor::default().with_env());
        let adapter = pollster::block_on(instance.request_adapter(&wgpu::RequestAdapterOptions {
            power_preference: wgpu::PowerPreference::HighPerformance,
            ..Default::default()
        }))
        .unwrap();
        eprintln!("mipmap coverage: {:?}", adapter.get_info());
        let (device, queue) =
            pollster::block_on(adapter.request_device(&Default::default(), None)).unwrap();
        let filter = Mipmaps::new(&device);
        let black = [0, 0, 0, 255];
        let white = [255; 4];
        let clear_red = [255, 0, 0, 0];
        // Read the 1x1 level. 75% linear white encodes to sRGB 225. The
        // second tile has 60% coverage and two white pixels out of three.
        for (width, pixels, expected) in [
            (
                4,
                [black, white, white, white].repeat(4),
                [225, 225, 225, 255],
            ),
            (
                5,
                vec![clear_red, clear_red, white, white, black],
                [213, 213, 213, 153],
            ),
        ] {
            let height = pixels.len() as u32 / width;
            let size = wgpu::Extent3d {
                width,
                height,
                depth_or_array_layers: 1,
            };
            let texture = device.create_texture(&wgpu::TextureDescriptor {
                label: None,
                size,
                mip_level_count: size.max_mips(wgpu::TextureDimension::D2),
                sample_count: 1,
                dimension: wgpu::TextureDimension::D2,
                format: FORMAT,
                usage: wgpu::TextureUsages::COPY_DST
                    | wgpu::TextureUsages::COPY_SRC
                    | wgpu::TextureUsages::TEXTURE_BINDING
                    | wgpu::TextureUsages::RENDER_ATTACHMENT,
                view_formats: &[],
            });
            queue.write_texture(
                texture.as_image_copy(),
                &pixels.concat(),
                wgpu::TexelCopyBufferLayout {
                    bytes_per_row: Some(width * 4),
                    ..Default::default()
                },
                size,
            );
            let result = device.create_buffer(&wgpu::BufferDescriptor {
                label: None,
                size: 4,
                mapped_at_creation: false,
                usage: wgpu::BufferUsages::MAP_READ | wgpu::BufferUsages::COPY_DST,
            });
            let mut encoder = device.create_command_encoder(&Default::default());
            filter.generate(&device, &mut encoder, &texture);
            encoder.copy_texture_to_buffer(
                wgpu::TexelCopyTextureInfo {
                    mip_level: texture.mip_level_count() - 1,
                    ..texture.as_image_copy()
                },
                wgpu::TexelCopyBufferInfo {
                    buffer: &result,
                    layout: Default::default(),
                },
                wgpu::Extent3d {
                    width: 1,
                    height: 1,
                    depth_or_array_layers: 1,
                },
            );
            queue.submit([encoder.finish()]);
            result
                .slice(..)
                .map_async(wgpu::MapMode::Read, |res| res.unwrap());
            device.poll(wgpu::Maintain::Wait);
            let pixel = result.slice(..).get_mapped_range();
            for (actual, target) in pixel.iter().zip(expected) {
                assert!(
                    actual.abs_diff(target) <= 2,
                    "unexpected mip pixel {:?}",
                    &*pixel
                );
            }
        }
    }
}
