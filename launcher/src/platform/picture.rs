//! The game picture alone needs a pixel-exact sampler. Overlays and the rest
//! of the UI continue through egui's regular image pipeline.

use egui::{epaint::ClippedPrimitive, Painter, Rect, TextureId, TexturesDelta};
use egui_wgpu::{Renderer, ScreenDescriptor};

/// Upload whole images and ordered partial updates before painting.
pub fn upload_textures(
    renderer: &mut Renderer,
    device: &wgpu::Device,
    queue: &wgpu::Queue,
    textures: &mut TexturesDelta,
) {
    for (id, deltas) in textures.set.drain() {
        for delta in deltas {
            renderer.update_texture(device, queue, id, &delta);
        }
    }
}

/// Release textures after painting or when the frame will not be submitted.
pub fn free_textures(renderer: &mut Renderer, textures: &mut TexturesDelta) {
    for id in textures.free.drain() {
        renderer.free_texture(&id);
    }
}

/// Keep the browser shader's texture view and bind group across frames.
pub(crate) const REUSE_TEXTURE: bool = cfg!(target_arch = "wasm32");

#[cfg(not(target_arch = "wasm32"))]
pub(crate) fn paint(painter: &Painter, id: TextureId, rect: Rect) {
    painter.image(
        id,
        rect,
        Rect::from_min_max(egui::pos2(0., 0.), egui::pos2(1., 1.)),
        egui::Color32::WHITE,
    );
}

#[cfg(not(target_arch = "wasm32"))]
pub fn prepare(
    _: &mut [ClippedPrimitive],
    _: &mut Renderer,
    _: &wgpu::Device,
    _: &wgpu::Queue,
    _: wgpu::TextureFormat,
    _: &ScreenDescriptor,
) {
}

#[cfg(target_arch = "wasm32")]
pub(crate) use web::paint;
#[cfg(target_arch = "wasm32")]
pub use web::{prepare, same_shapes};

#[cfg(target_arch = "wasm32")]
mod web {
    use super::*;
    use egui::epaint::{PaintCallback, PaintCallbackInfo, Primitive};
    use egui_wgpu::{Callback, CallbackResources, CallbackTrait};
    use std::sync::Arc;

    struct Picture(TextureId);

    /// Other shapes use egui's equality. Our marker is recreated on each UI
    /// pass, so compare its value rather than the callback Arc's identity.
    pub fn same_shapes(a: &[egui::epaint::ClippedShape], b: &[egui::epaint::ClippedShape]) -> bool {
        use egui::Shape;
        a.len() == b.len() && a.iter().zip(b).all(|(a, b)| {
            if a == b {
                return true;
            }
            match (&a.shape, &b.shape) {
                (Shape::Callback(x), Shape::Callback(y)) => {
                    a.clip_rect == b.clip_rect && x.rect == y.rect && matches!(
                        (x.callback.downcast_ref::<Picture>(), y.callback.downcast_ref::<Picture>()),
                        (Some(Picture(x)), Some(Picture(y))) if x == y
                    )
                }
                _ => false,
            }
        })
    }

    pub(crate) fn paint(painter: &Painter, id: TextureId, rect: Rect) {
        painter.add(PaintCallback {
            rect,
            callback: Arc::new(Picture(id)),
        });
    }

    struct Game {
        pipeline: wgpu::RenderPipeline,
        rect: wgpu::Buffer,
        group: wgpu::BindGroup,
        texture: wgpu::Texture,
    }

    impl Game {
        fn new(device: &wgpu::Device, format: wgpu::TextureFormat, texture: wgpu::Texture) -> Self {
            let shader = device.create_shader_module(wgpu::include_wgsl!("picture.wgsl"));
            let pipeline = device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
                label: Some("game picture"),
                layout: None,
                vertex: wgpu::VertexState {
                    module: &shader,
                    entry_point: Some("vertex"),
                    buffers: &[],
                    compilation_options: Default::default(),
                },
                fragment: Some(wgpu::FragmentState {
                    module: &shader,
                    entry_point: Some("fragment"),
                    targets: &[Some(format.into())],
                    compilation_options: Default::default(),
                }),
                primitive: Default::default(),
                depth_stencil: None,
                multisample: Default::default(),
                multiview_mask: None,
                cache: None,
            });
            let rect = device.create_buffer(&wgpu::BufferDescriptor {
                label: Some("game rect"),
                size: 16,
                usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
                mapped_at_creation: false,
            });
            let group = Self::bind(device, &pipeline, &rect, &texture);
            Self {
                pipeline,
                rect,
                group,
                texture,
            }
        }

        fn bind(
            device: &wgpu::Device,
            pipeline: &wgpu::RenderPipeline,
            rect: &wgpu::Buffer,
            texture: &wgpu::Texture,
        ) -> wgpu::BindGroup {
            let view = texture.create_view(&Default::default());
            device.create_bind_group(&wgpu::BindGroupDescriptor {
                label: Some("game picture"),
                layout: &pipeline.get_bind_group_layout(0),
                entries: &[
                    wgpu::BindGroupEntry {
                        binding: 0,
                        resource: wgpu::BindingResource::TextureView(&view),
                    },
                    wgpu::BindGroupEntry {
                        binding: 1,
                        resource: rect.as_entire_binding(),
                    },
                ],
            })
        }
    }

    /// Resolve the single active game's marker after egui uploads its texture.
    /// The renderer owns GPU handles, which cannot cross threads in a callback.
    pub fn prepare(
        prims: &mut [ClippedPrimitive],
        renderer: &mut Renderer,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        format: wgpu::TextureFormat,
        screen: &ScreenDescriptor,
    ) {
        for prim in prims {
            let Primitive::Callback(cb) = &mut prim.primitive else {
                continue;
            };
            let Some(Picture(id)) = cb.callback.downcast_ref::<Picture>() else {
                continue;
            };
            let texture = renderer
                .texture(id)
                .and_then(|t| t.texture.clone())
                .expect("managed game texture");
            let resources = &mut renderer.callback_resources;
            let game = resources
                .entry::<Game>()
                .or_insert_with(|| Game::new(device, format, texture.clone()));
            if game.texture != texture {
                game.group = Game::bind(device, &game.pipeline, &game.rect, &texture);
                game.texture = texture;
            }
            let px = |v: f32| (v * screen.pixels_per_point).round() as i32;
            let [x, y] = [px(cb.rect.left()), px(cb.rect.top())];
            let bounds = [x, y, px(cb.rect.right()) - x, px(cb.rect.bottom()) - y];
            queue.write_buffer(&game.rect, 0, bounds.map(i32::to_le_bytes).as_flattened());
            *cb = Callback::new_paint_callback(cb.rect, Draw);
            return;
        }
        renderer.callback_resources.remove::<Game>();
    }

    struct Draw;
    impl CallbackTrait for Draw {
        fn paint(
            &self,
            _: PaintCallbackInfo,
            pass: &mut wgpu::RenderPass<'static>,
            resources: &CallbackResources,
        ) {
            let game = resources.get::<Game>().expect("prepared game picture");
            pass.set_pipeline(&game.pipeline);
            pass.set_bind_group(0, &game.group, &[]);
            pass.draw(0..3, 0..1);
        }
    }
}
