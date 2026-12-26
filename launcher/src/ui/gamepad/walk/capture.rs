//! Optional native GPU readback of the actual Launcher canvas; no winit surface or display.
use super::{DPadDown, East, LeftTrigger, South, Start, Walk};
use std::path::Path;

const FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::Bgra8Unorm;

#[test]
#[ignore = "headless Vulkan; set RELIFT_LICENSE_CAPTURE and RELIFT_LICENSE_COMPONENTS"]
fn capture_license_pages() {
    let output = std::path::PathBuf::from(std::env::var_os("RELIFT_LICENSE_CAPTURE").unwrap());
    let components =
        std::path::PathBuf::from(std::env::var_os("RELIFT_LICENSE_COMPONENTS").unwrap());
    let geometry = std::fs::read_to_string(output.join("surface-sizes.tsv")).ok();
    let surfaces: std::collections::HashMap<_, _> = geometry
        .as_deref()
        .unwrap_or("")
        .lines()
        .map(|line| {
            let [key, width, height]: [&str; 3] =
                line.split('\t').collect::<Vec<_>>().try_into().unwrap();
            (
                key,
                egui::vec2(width.parse().unwrap(), height.parse().unwrap()),
            )
        })
        .collect();
    assert!(surfaces.is_empty() || surfaces.len() == 16);
    pollster::block_on(async {
        let mut desc = wgpu::InstanceDescriptor::new_without_display_handle();
        desc.backends = wgpu::Backends::VULKAN;
        let instance = wgpu::Instance::new(desc);
        let adapter = instance
            .request_adapter(&wgpu::RequestAdapterOptions::default())
            .await
            .unwrap();
        eprintln!("native offscreen adapter: {:?}", adapter.get_info());
        let (device, queue) = adapter.request_device(&Default::default()).await.unwrap();
        for (width, height) in [(1280, 800), (390, 844)] {
            for theme in ["light", "dark"] {
                let mut w = Walk::new(width);
                w.app.dark = theme == "dark";
                w.settle();
                crate::ui::install_fonts_from(&w.ctx, crate::ui::system_heading_face());
                w.settle();
                w.app.components = crate::Manager::new(
                    Some(components.clone()),
                    None,
                    std::sync::Arc::new(crate::FileTransport),
                );
                // Builder 30 begins with unread update offers. Match that state,
                // without starting discovery, a download, or an installation.
                w.app.upgrade.offer = Some(crate::releases::Offer {
                    version: "1.2.1".into(),
                    hash: "0".repeat(64),
                    size: 24_000_000,
                    url: String::new(),
                    note: String::new(),
                });
                let mut renderer = egui_wgpu::Renderer::new(&device, FORMAT, Default::default());
                let key = |view| format!("{view}-{width}x{height}-{theme}");
                let path = |view| output.join(format!("actual-{}.png", key(view)));
                let size = |view| {
                    surfaces
                        .get(key(view).as_str())
                        .copied()
                        .unwrap_or(egui::vec2(width as f32, height as f32))
                };
                w.size = size("builder-library");
                crate::ui::navigation::gamepad(&w.ctx, super::Family::Xbox);
                w.settle();
                screenshot(
                    &mut w,
                    &device,
                    &queue,
                    &mut renderer,
                    &path("builder-library"),
                );
                w.size = size("builder-source");
                w.press(LeftTrigger);
                assert!(w.shown("Choose a source"));
                screenshot(
                    &mut w,
                    &device,
                    &queue,
                    &mut renderer,
                    &path("builder-source"),
                );
                w.press(East);
                w.size = size("licenses-index");
                w.press(Start);
                w.press(DPadDown);
                w.press(DPadDown);
                w.check("capture settings tile", "Licenses");
                w.press(South);
                assert!(w.shown("Downloaded components"));
                assert!(w.text(w.focus()).contains("relift Launcher"));
                screenshot(
                    &mut w,
                    &device,
                    &queue,
                    &mut renderer,
                    &path("licenses-index"),
                );
                for _ in 0..3 {
                    w.press(DPadDown);
                }
                assert!(w.text(w.focus()).contains("LLVM for the browser"));
                w.size = size("licenses-llvm");
                w.press(South);
                assert!(w.shown("The LLVM Project is under the Apache License"));
                screenshot(
                    &mut w,
                    &device,
                    &queue,
                    &mut renderer,
                    &path("licenses-llvm"),
                );
                let initial = w.text(egui::Rect::EVERYTHING);
                let stick = egui::Id::unique("launcher-right-stick-y");
                w.ctx.data_mut(|d| d.insert_temp(stick, -1f32));
                for _ in 0..30 {
                    w.draw(egui::RawInput::default());
                }
                assert_ne!(
                    w.text(egui::Rect::EVERYTHING),
                    initial,
                    "right stick must scroll the real reader"
                );
                w.ctx.data_mut(|d| d.insert_temp(stick, 0f32));
                w.press(East);
                assert!(w.text(w.focus()).contains("LLVM for the browser"));
                w.press(East);
                w.check("capture settings return", "Licenses");
            }
        }
    });
}

#[test]
#[ignore = "headless Vulkan; set RELIFT_QUEUE_CAPTURE"]
fn capture_build_queue() {
    let output = std::path::PathBuf::from(std::env::var_os("RELIFT_QUEUE_CAPTURE").unwrap());
    pollster::block_on(async {
        let mut desc = wgpu::InstanceDescriptor::new_without_display_handle();
        desc.backends = wgpu::Backends::VULKAN;
        let instance = wgpu::Instance::new(desc);
        let adapter = instance.request_adapter(&Default::default()).await.unwrap();
        eprintln!("native queue adapter: {:?}", adapter.get_info());
        let (device, queue) = adapter.request_device(&Default::default()).await.unwrap();
        for width in [1280, 390] {
            for theme in ["light", "dark"] {
                let mut w = Walk::new(width);
                w.app.dark = theme == "dark";
                w.settle();
                crate::ui::install_fonts_from(&w.ctx, crate::ui::system_heading_face());
                let [live, _, _, _] = super::populate_queue(&mut w);
                let mut renderer = egui_wgpu::Renderer::new(&device, FORMAT, Default::default());
                for state in ["queue", "paused", "dismiss"] {
                    if state == "paused" {
                        crate::QueueSink::pause_job(&mut w.jobs, live, true);
                        w.settle();
                    }
                    if state == "dismiss" && width == 390 {
                        for _ in 0..4 {
                            w.press(DPadDown);
                        }
                        w.press(super::DPadRight);
                        w.check("dismiss scroll", "Dismiss");
                        let pos = egui::pos2(389., 2.);
                        for pressed in [true, false] {
                            w.draw(egui::RawInput {
                                events: vec![
                                    egui::Event::PointerMoved(pos),
                                    egui::Event::PointerButton {
                                        pos,
                                        button: egui::PointerButton::Primary,
                                        pressed,
                                        modifiers: Default::default(),
                                    },
                                ],
                                ..Default::default()
                            });
                        }
                        w.settle();
                    }
                    let visible = |label: &str| {
                        w.frame.shapes.iter().any(|s| match &s.shape {
                            egui::Shape::Text(t) if t.galley.text() == label => s
                                .clip_rect
                                .shrink2(egui::vec2(0., 20.))
                                .contains(t.visual_bounding_rect().center()),
                            _ => false,
                        })
                    };
                    if state == "dismiss" {
                        assert!(visible("Dismiss"));
                    } else {
                        assert!(visible("Move up"));
                        assert!(visible(if state == "queue" { "Pause" } else { "Resume" }));
                    }
                    screenshot(
                        &mut w,
                        &device,
                        &queue,
                        &mut renderer,
                        &output.join(format!("native-{state}-{width}-{theme}.png")),
                    );
                }
            }
        }
    });
}

#[test]
#[ignore = "requires headless Vulkan"]
fn texture_updates_are_consumed_and_retired() {
    use crate::platform::picture::{free_textures, upload_textures};
    use egui::{Color32, ColorImage, Context, TextureOptions};

    pollster::block_on(async {
        let mut desc = wgpu::InstanceDescriptor::new_without_display_handle();
        desc.backends = wgpu::Backends::VULKAN;
        let instance = wgpu::Instance::new(desc);
        let adapter = instance.request_adapter(&Default::default()).await.unwrap();
        let (device, queue) = adapter.request_device(&Default::default()).await.unwrap();
        let mut renderer = egui_wgpu::Renderer::new(&device, FORMAT, Default::default());
        let ctx = Context::default();
        let load = |name| {
            ctx.load_texture(
                name,
                ColorImage::filled([2, 2], Color32::BLACK),
                TextureOptions::NEAREST,
            )
        };
        let old = load("old");
        let old_id = old.id();
        let mut first = ctx.run_ui(Default::default(), |_| {}).textures_delta;
        upload_textures(&mut renderer, &device, &queue, &mut first);
        free_textures(&mut renderer, &mut first);
        assert!(first.is_empty());
        assert!(renderer.texture(&old_id).is_some());

        let mut new = load("new");
        let new_id = new.id();
        for (x, color) in [Color32::RED, Color32::GREEN].into_iter().enumerate() {
            new.set_partial(
                [x, 0],
                ColorImage::filled([1, 1], color),
                TextureOptions::NEAREST,
            );
        }
        drop(old);
        let mut frame = ctx.run_ui(Default::default(), |_| {}).textures_delta;
        assert_eq!(frame.set[&new_id].len(), 3);
        assert!(frame.free.contains(&old_id));
        upload_textures(&mut renderer, &device, &queue, &mut frame);
        assert!(frame.set.is_empty());
        assert!(renderer.texture(&new_id).is_some());
        assert!(renderer.texture(&old_id).is_some());
        free_textures(&mut renderer, &mut frame);
        assert!(frame.is_empty());
        assert!(renderer.texture(&old_id).is_none());
        assert!(renderer.texture(&new_id).is_some());
        queue.submit([]);
        device.poll(wgpu::PollType::wait_indefinitely()).unwrap();
    });
}

fn screenshot(
    w: &mut Walk,
    device: &wgpu::Device,
    queue: &wgpu::Queue,
    renderer: &mut egui_wgpu::Renderer,
    path: &Path,
) {
    let [width, height] = [w.size.x as u32, w.size.y as u32];
    let size = wgpu::Extent3d {
        width,
        height,
        depth_or_array_layers: 1,
    };
    let texture = device.create_texture(&wgpu::TextureDescriptor {
        label: Some("native launcher capture"),
        size,
        mip_level_count: 1,
        sample_count: 1,
        dimension: wgpu::TextureDimension::D2,
        format: FORMAT,
        usage: wgpu::TextureUsages::RENDER_ATTACHMENT | wgpu::TextureUsages::COPY_SRC,
        view_formats: &[],
    });
    crate::platform::picture::upload_textures(renderer, device, queue, &mut w.textures);
    let mut enc = device.create_command_encoder(&Default::default());
    let screen = egui_wgpu::ScreenDescriptor {
        size_in_pixels: [width, height],
        pixels_per_point: w.frame.pixels_per_point,
    };
    let prims = w
        .ctx
        .tessellate(w.frame.shapes.clone(), screen.pixels_per_point);
    let extra = renderer.update_buffers(device, queue, &mut enc, &prims, &screen);
    let view = texture.create_view(&Default::default());
    {
        let mut pass = enc
            .begin_render_pass(&wgpu::RenderPassDescriptor {
                color_attachments: &[Some(wgpu::RenderPassColorAttachment {
                    view: &view,
                    depth_slice: None,
                    resolve_target: None,
                    ops: wgpu::Operations {
                        load: wgpu::LoadOp::Clear(wgpu::Color::WHITE),
                        store: wgpu::StoreOp::Store,
                    },
                })],
                ..Default::default()
            })
            .forget_lifetime();
        renderer.render(&mut pass, &prims, &screen);
    }
    let bpr = (width * 4).div_ceil(256) * 256;
    let buffer = device.create_buffer(&wgpu::BufferDescriptor {
        label: None,
        size: (bpr * height) as u64,
        usage: wgpu::BufferUsages::COPY_DST | wgpu::BufferUsages::MAP_READ,
        mapped_at_creation: false,
    });
    enc.copy_texture_to_buffer(
        texture.as_image_copy(),
        wgpu::TexelCopyBufferInfo {
            buffer: &buffer,
            layout: wgpu::TexelCopyBufferLayout {
                offset: 0,
                bytes_per_row: Some(bpr),
                rows_per_image: Some(height),
            },
        },
        size,
    );
    queue.submit(extra.into_iter().chain(Some(enc.finish())));
    crate::platform::picture::free_textures(renderer, &mut w.textures);
    let slice = buffer.slice(..);
    slice.map_async(wgpu::MapMode::Read, |r| r.unwrap());
    device.poll(wgpu::PollType::wait_indefinitely()).unwrap();
    let data = slice.get_mapped_range().expect("mapped screenshot");
    let mut rgb = Vec::with_capacity((width * height * 3) as usize);
    for row in data.chunks_exact(bpr as usize) {
        for bgra in row[..width as usize * 4].as_chunks::<4>().0 {
            rgb.extend([bgra[2], bgra[1], bgra[0]]);
        }
    }
    let mut output = relift_cache::StreamWriter::new(path).unwrap();
    let mut png = png::Encoder::new(&mut output, width, height);
    png.set_color(png::ColorType::Rgb);
    png.write_header().unwrap().write_image_data(&rgb).unwrap();
    output.finish().unwrap();
    eprintln!("wrote {}", path.display());
}
