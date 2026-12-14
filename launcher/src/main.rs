//! relift launcher: winit window rendering `Launcher` through egui-wgpu.
//! `--screenshot <file.png>` also writes the first settled frame and exits.

use std::sync::Arc;

use egui_wgpu::{Renderer, RendererOptions, ScreenDescriptor};
use relift_launcher::{Backend, Launcher};
use winit::application::ApplicationHandler;
use winit::event::WindowEvent;
use winit::event_loop::{ActiveEventLoop, ControlFlow, EventLoop};
use winit::window::{Window, WindowId};

const FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::Bgra8Unorm;

struct Gfx {
    window: Arc<Window>,
    surface: wgpu::Surface<'static>,
    config: wgpu::SurfaceConfiguration,
    device: wgpu::Device,
    queue: wgpu::Queue,
    renderer: Renderer,
    state: egui_winit::State,
}

struct App {
    gfx: Option<Gfx>,
    ctx: egui::Context,
    launcher: Launcher,
    backend: Backend,
    shot: Option<String>,
    frames: u32,
    size: winit::dpi::LogicalSize<u32>,
}

impl App {
    fn init(&mut self, el: &ActiveEventLoop) {
        let attrs = Window::default_attributes()
            .with_title("relift")
            .with_inner_size(self.size);
        let window = Arc::new(el.create_window(attrs).expect("window"));
        let instance = wgpu::Instance::new(wgpu::InstanceDescriptor::new_without_display_handle());
        let surface = instance.create_surface(window.clone()).expect("surface");
        let adapter = pollster::block_on(instance.request_adapter(&wgpu::RequestAdapterOptions {
            compatible_surface: Some(&surface),
            ..Default::default()
        }))
        .expect("adapter");
        eprintln!("adapter: {:?}", adapter.get_info());
        let (device, queue) =
            pollster::block_on(adapter.request_device(&wgpu::DeviceDescriptor::default()))
                .expect("device");
        let size = window.inner_size();
        let mut config = surface
            .get_default_config(&adapter, size.width.max(1), size.height.max(1))
            .expect("config");
        config.format = FORMAT;
        config.usage |= wgpu::TextureUsages::COPY_SRC;
        surface.configure(&device, &config);
        let renderer = Renderer::new(&device, FORMAT, RendererOptions::default());
        let state = egui_winit::State::new(
            self.ctx.clone(),
            egui::ViewportId::ROOT,
            &*window,
            None,
            None,
            None,
        );
        self.gfx = Some(Gfx {
            window,
            surface,
            config,
            device,
            queue,
            renderer,
            state,
        });
    }

    fn redraw(&mut self, el: &ActiveEventLoop) {
        let Some(g) = self.gfx.as_mut() else { return };
        self.backend.poll_games();
        let raw = g.state.take_egui_input(&g.window);
        let (launcher, backend) = (&mut self.launcher, &mut self.backend);
        let out = self.ctx.run_ui(raw, |ui| {
            let lib = backend.entries_snapshot();
            launcher.show(ui, &lib, backend)
        });
        g.state
            .handle_platform_output(&g.window, out.platform_output);
        for (id, delta) in &out.textures_delta.set {
            g.renderer.update_texture(&g.device, &g.queue, *id, delta);
        }
        let prims = self.ctx.tessellate(out.shapes, out.pixels_per_point);
        let sd = ScreenDescriptor {
            size_in_pixels: [g.config.width, g.config.height],
            pixels_per_point: out.pixels_per_point,
        };
        let frame = match g.surface.get_current_texture() {
            wgpu::CurrentSurfaceTexture::Success(f)
            | wgpu::CurrentSurfaceTexture::Suboptimal(f) => f,
            _ => {
                g.surface.configure(&g.device, &g.config);
                g.window.request_redraw();
                return;
            }
        };
        let view = frame.texture.create_view(&Default::default());
        let mut enc = g.device.create_command_encoder(&Default::default());
        let extra = g
            .renderer
            .update_buffers(&g.device, &g.queue, &mut enc, &prims, &sd);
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
            g.renderer.render(&mut pass, &prims, &sd);
        }
        let (w, h) = (g.config.width, g.config.height);
        let bpr = (w * 4).div_ceil(256) * 256;
        let buf = self.shot.as_ref().filter(|_| self.frames >= 5).map(|_| {
            let b = g.device.create_buffer(&wgpu::BufferDescriptor {
                label: None,
                size: (bpr * h) as u64,
                usage: wgpu::BufferUsages::COPY_DST | wgpu::BufferUsages::MAP_READ,
                mapped_at_creation: false,
            });
            enc.copy_texture_to_buffer(
                frame.texture.as_image_copy(),
                wgpu::TexelCopyBufferInfo {
                    buffer: &b,
                    layout: wgpu::TexelCopyBufferLayout {
                        offset: 0,
                        bytes_per_row: Some(bpr),
                        rows_per_image: Some(h),
                    },
                },
                wgpu::Extent3d {
                    width: w,
                    height: h,
                    depth_or_array_layers: 1,
                },
            );
            b
        });
        g.queue.submit(extra.into_iter().chain(Some(enc.finish())));
        frame.present();
        for id in &out.textures_delta.free {
            g.renderer.free_texture(id);
        }
        self.frames += 1;
        if let (Some(b), Some(path)) = (buf, self.shot.clone()) {
            let slice = b.slice(..);
            slice.map_async(wgpu::MapMode::Read, |r| r.expect("map"));
            g.device
                .poll(wgpu::PollType::wait_indefinitely())
                .expect("poll");
            let data = slice.get_mapped_range();
            let mut rgba = Vec::with_capacity((w * h * 4) as usize);
            for y in 0..h as usize {
                for px in data[y * bpr as usize..][..w as usize * 4]
                    .as_chunks::<4>()
                    .0
                {
                    rgba.extend_from_slice(&[px[2], px[1], px[0], 255]);
                }
            }
            let mut png = Vec::new();
            let mut enc = png::Encoder::new(&mut png, w, h);
            enc.set_color(png::ColorType::Rgba);
            enc.set_depth(png::BitDepth::Eight);
            enc.write_header()
                .expect("png header")
                .write_image_data(&rgba)
                .expect("png data");
            relift_cache::write_if_changed(std::path::Path::new(&path), &png).expect("write png");
            eprintln!("screenshot {path} {w}x{h}");
            el.exit();
        } else {
            g.window.request_redraw();
        }
    }
}

impl ApplicationHandler for App {
    fn resumed(&mut self, el: &ActiveEventLoop) {
        if self.gfx.is_none() {
            self.init(el);
        }
    }

    fn window_event(&mut self, el: &ActiveEventLoop, _: WindowId, ev: WindowEvent) {
        if let Some(g) = self.gfx.as_mut() {
            let _ = g.state.on_window_event(&g.window, &ev);
        }
        match ev {
            WindowEvent::CloseRequested => el.exit(),
            WindowEvent::Resized(s) => {
                if let Some(g) = self.gfx.as_mut() {
                    g.config.width = s.width.max(1);
                    g.config.height = s.height.max(1);
                    g.surface.configure(&g.device, &g.config);
                }
            }
            WindowEvent::RedrawRequested => self.redraw(el),
            _ => {}
        }
    }
}

fn main() {
    let mut args = std::env::args().skip(1);
    let (mut shot, mut paths, mut cli, mut jobs, mut dump) = (
        None,
        Vec::<std::path::PathBuf>::new(),
        None,
        Vec::<String>::new(),
        false,
    );
    let mut size = winit::dpi::LogicalSize::new(960, 640);
    while let Some(a) = args.next() {
        match a.as_str() {
            "--size" => {
                let value = args.next().expect("--size WIDTHxHEIGHT");
                let (w, h) = value.split_once('x').expect("--size WIDTHxHEIGHT");
                size = winit::dpi::LogicalSize::new(
                    w.parse().expect("width"),
                    h.parse().expect("height"),
                );
            }
            "--screenshot" => shot = args.next(),
            "--library" => paths.push(args.next().expect("--library <path>").into()),
            "--cli" => cli = args.next().map(Into::into),
            "--enqueue" => jobs.push(
                args.next()
                    .expect("--enqueue <program> [args...] as one string, split on spaces"),
            ),
            "--dump" => dump = true,
            _ => {}
        }
    }
    let backend = Backend::new(paths, cli);
    for j in &jobs {
        let inv: Vec<String> = j.split(' ').map(String::from).collect();
        backend.enqueue(&inv.join(" "), "cli", &inv);
    }
    if dump || !jobs.is_empty() {
        for e in relift_launcher::LibrarySource::entries(&backend) {
            println!("entry {} | {} | {}", e.id, e.title, e.detail);
        }
        for p in backend.paths().iter().filter(|p| p.is_file()) {
            match relift_launcher::inspect(p) {
                Ok(b) => println!("inspect {}: ok version {:?}", p.display(), b.version),
                Err(e) => println!("inspect {}: {e}", p.display()),
            }
        }
        for p in &backend.library().problems {
            println!("problem {}: {}", p.path.display(), p.error);
        }
        if let Some(h) = backend.start_worker() {
            h.join().unwrap();
        }
        for j in backend.queue().lock().unwrap().jobs() {
            println!("job {} {:?}", j.invocation().join(" "), j.state());
        }
        return;
    }
    let el = EventLoop::new().expect("event loop");
    el.set_control_flow(ControlFlow::Poll);
    let mut launcher = Launcher::default();
    launcher.relift = backend.cli().map(Into::into);
    launcher.library_root = backend.paths().first().cloned();
    let mut app = App {
        gfx: None,
        ctx: egui::Context::default(),
        launcher,
        backend,
        shot,
        size,
        frames: 0,
    };
    el.run_app(&mut app).expect("run");
}
