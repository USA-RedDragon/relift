//! relift launcher: winit window rendering `Launcher` through egui-wgpu.
//! `--screenshot <file.png>` also writes the first settled frame and exits.
//! `--build-settings <project>` opens that project's Build settings first.

use std::sync::Arc;

#[cfg(target_os = "android")]
use crate as relift_launcher;
use egui_wgpu::{Renderer, RendererOptions, ScreenDescriptor};
use relift_launcher::{Backend, Launcher, Navigate, QueueSink};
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

#[derive(Default, PartialEq, Eq)]
enum Close {
    #[default]
    Open,
    Confirm,
    Stopping,
}

impl Close {
    fn request(&mut self, pending: usize) -> bool {
        if pending == 0 {
            return true;
        }
        if *self == Self::Open {
            *self = Self::Confirm;
        }
        false
    }
    fn show(&mut self, ctx: &egui::Context, backend: &Backend) {
        if *self == Self::Open {
            return;
        }
        let frame = egui::Frame::popup(&ctx.global_style())
            .inner_margin(20)
            .corner_radius(12);
        let response = egui::Modal::new(egui::Id::new("stop-builds"))
            .frame(frame)
            .show(ctx, |ui| {
                ui.set_width((ctx.content_rect().width() - 72.).clamp(260., 380.));
                if *self == Self::Stopping {
                    ui.label("Stopping builds…");
                    return;
                }
                ui.heading(egui::RichText::new("Stop building and quit?").strong());
                ui.add_space(4.);
                ui.label("The current build will stop. Queued builds will be removed.");
                ui.add_space(12.);
                ui.horizontal(|ui| {
                    let width = ((ui.available_width() - 12.) / 2.).min(136.);
                    ui.spacing_mut().item_spacing.x = 12.;
                    ui.add_space((ui.available_width() - width * 2. - 12.).max(0.));
                    let keep = ui.add_sized([width, 44.], egui::Button::new("Keep building"));
                    if ui.memory(|m| m.focused().is_none()) {
                        keep.request_focus();
                    }
                    if keep.has_focus() {
                        ui.painter().rect_stroke(
                            keep.rect.expand(2.),
                            9,
                            egui::Stroke::new(2., egui::Color32::from_rgb(47, 98, 208)),
                            egui::StrokeKind::Outside,
                        );
                    }
                    if keep.nav().clicked() {
                        *self = Self::Open;
                    }
                    if ui
                        .add_sized(
                            [width, 44.],
                            egui::Button::new(
                                egui::RichText::new("Stop and quit").color(egui::Color32::WHITE),
                            )
                            .fill(egui::Color32::from_rgb(180, 35, 35)),
                        )
                        .nav()
                        .clicked()
                    {
                        backend.stop_builds();
                        *self = Self::Stopping;
                    }
                });
            });
        if *self == Self::Confirm && response.should_close() {
            *self = Self::Open;
        }
    }
}

struct App {
    #[cfg(target_os = "android")]
    native_keys: std::collections::VecDeque<egui::Key>,
    theme: Option<bool>,
    pads: Option<relift_launcher::Gamepads>,
    close: Close,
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
        self.launcher.dark = self
            .theme
            .unwrap_or_else(|| el.system_theme() == Some(winit::window::Theme::Dark));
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
        let caps = surface.get_capabilities(&adapter);
        if let Some(format) = [FORMAT, wgpu::TextureFormat::Rgba8Unorm]
            .into_iter()
            .find(|f| caps.formats.contains(f))
        {
            config.format = format;
        }
        if self.shot.is_some() {
            config.usage |= wgpu::TextureUsages::COPY_SRC;
        }
        surface.configure(&device, &config);
        let renderer = Renderer::new(&device, config.format, RendererOptions::default());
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
        if self.close == Close::Stopping && self.backend.pending() == 0 {
            el.exit();
            return;
        }
        self.backend.poll_games();
        let mut raw = g.state.take_egui_input(&g.window);
        #[cfg(target_os = "android")]
        crate::ui::gamepad::android_input(&self.ctx, &mut raw, self.native_keys.pop_front());
        if let Some(pads) = &mut self.pads {
            pads.poll(&self.ctx, &mut raw);
        }
        let (launcher, backend) = (&mut self.launcher, &mut self.backend);
        backend.extra_libraries = launcher.extra_libraries().map(Into::into);
        backend.select_cli(&launcher.components);
        if launcher.relift.as_deref() != backend.cli() {
            launcher.relift = backend.cli().map(Into::into);
        }
        let out = self.ctx.run_ui(raw, |ui| {
            let lib = backend.entries_snapshot();
            if self.close != Close::Open {
                ui.disable();
                ui.set_opacity(1.);
            }
            launcher.show(ui, &lib, backend);
            self.close.show(ui.ctx(), backend);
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
        if launcher.presented() {
            el.exit();
            return;
        }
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
                    if g.config.format == FORMAT {
                        rgba.extend_from_slice(&[px[2], px[1], px[0], 255]);
                    } else {
                        rgba.extend_from_slice(px);
                    }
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

    #[cfg(target_os = "android")]
    fn suspended(&mut self, _: &ActiveEventLoop) {
        self.gfx = None;
        self.ctx = egui::Context::default();
    }

    fn window_event(&mut self, el: &ActiveEventLoop, _: WindowId, ev: WindowEvent) {
        #[cfg(target_os = "android")]
        if let WindowEvent::KeyboardInput { event, .. } = &ev {
            if let Some(key) = crate::ui::gamepad::android_key(event.physical_key) {
                if event.state.is_pressed()
                    && self.native_keys.len() < 32
                    && (!event.repeat
                        || matches!(
                            key,
                            egui::Key::ArrowLeft
                                | egui::Key::ArrowRight
                                | egui::Key::ArrowUp
                                | egui::Key::ArrowDown
                        ))
                {
                    self.native_keys.push_back(key);
                }
                return;
            }
        }
        if let Some(g) = self.gfx.as_mut() {
            let _ = g.state.on_window_event(&g.window, &ev);
        }
        match ev {
            WindowEvent::CloseRequested => {
                if self.close.request(self.backend.pending()) {
                    el.exit();
                }
            }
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

#[cfg(not(target_os = "android"))]
fn main() {
    // Keep this before staging, backend creation, downloads, and the window loop:
    // the standalone Windows executable has no adjacent license directory.
    if std::env::args_os().nth(1).as_deref() == Some(std::ffi::OsStr::new("--licenses")) {
        use std::io::Write;
        let mut out = std::io::stdout().lock();
        for (name, text) in [
            ("FONT-NOTICES", include_str!("../licenses/FONT-NOTICES")),
            (
                "verbatimfonttexts/UFL.txt",
                include_str!("../licenses/verbatimfonttexts/UFL.txt"),
            ),
            (
                "verbatimfonttexts/OFL.txt",
                include_str!("../licenses/verbatimfonttexts/OFL.txt"),
            ),
            (
                "verbatimfonttexts/Hack-Regular.txt",
                include_str!("../licenses/verbatimfonttexts/Hack-Regular.txt"),
            ),
            (
                "verbatimfonttexts/emoji-icon-font-mit-license.txt",
                include_str!("../licenses/verbatimfonttexts/emoji-icon-font-mit-license.txt"),
            ),
        ] {
            if let Err(e) = writeln!(out, "===== {name} =====\n{text}") {
                eprintln!("Could not print licenses: {e}");
                std::process::exit(1);
            }
        }
        return;
    }
    #[cfg(target_os = "linux")]
    if std::env::args_os().nth(1).as_deref() == Some(std::ffi::OsStr::new("--stage-copy")) {
        if let Err(e) = relift_launcher::stage_copy() {
            eprintln!("Could not stage launcher: {e}");
            std::process::exit(1);
        }
        return;
    }
    run()
}

#[cfg(target_os = "android")]
#[no_mangle]
fn android_main(app: winit::platform::android::activity::AndroidApp) {
    crate::android::start(app.clone());
    run(app);
    crate::android::stop();
}

fn run(#[cfg(target_os = "android")] app: winit::platform::android::activity::AndroidApp) {
    let mut args = std::env::args().skip(1);
    let mut preview = false;
    let (mut components_dir, mut components_index) = (None::<std::path::PathBuf>, None::<String>);
    let (mut shot, mut paths, mut cli, mut jobs, mut dump) = (
        None,
        Vec::<std::path::PathBuf>::new(),
        None,
        Vec::<String>::new(),
        false,
    );
    let mut size = winit::dpi::LogicalSize::new(960, 640);
    let mut pad = None::<String>;
    let mut dark = None;
    let mut build_settings = None::<std::path::PathBuf>;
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
            "--components-dir" => {
                components_dir = Some(args.next().expect("--components-dir <path>").into());
            }
            "--prereleases" => preview = true,
            "--components-index" => {
                components_index = Some(args.next().expect("--components-index <path>"));
            }
            "--dump" => dump = true,
            "--pad" => pad = args.next(),
            "--build-settings" => build_settings = args.next().map(Into::into),
            "--dark" => dark = Some(true),
            "--light" => dark = Some(false),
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
    #[cfg(target_os = "android")]
    let el = {
        use winit::platform::android::EventLoopBuilderExtAndroid;
        EventLoop::builder()
            .with_android_app(app)
            .build()
            .expect("event loop")
    };
    #[cfg(not(target_os = "android"))]
    let el = EventLoop::new().expect("event loop");
    el.set_control_flow(ControlFlow::Poll);
    let mut launcher = Launcher::default();
    launcher.relift = backend.cli().map(Into::into);
    launcher.library_root = backend.paths().first().cloned();
    let index = components_index.or_else(|| {
        std::env::var("RELIFT_COMPONENTS_INDEX")
            .ok()
            .filter(|v| !v.is_empty())
    });
    let root = components_dir.or_else(relift_launcher::default_components_root);
    launcher.components = relift_launcher::Manager::desktop(root, index.as_deref(), preview);
    launcher.restore_preferences();
    if let Some(project) = &build_settings {
        launcher.open_build_settings(project);
    }
    launcher.start_checks(index.as_deref());

    let mut app = App {
        #[cfg(target_os = "android")]
        native_keys: Default::default(),
        theme: dark,
        pads: relift_launcher::Gamepads::open().map(|p| match &pad {
            Some(name) => p
                .with_family(name)
                .expect("--pad xbox, playstation or nintendo"),
            None => p,
        }),
        close: Close::Open,
        gfx: None,
        ctx: egui::Context::default(),
        launcher,
        backend,
        shot,
        size,
        frames: 0,
    };
    el.run_app(&mut app).expect("run");
    // Downloads stop here and keep their partial files, so the next start resumes them.
    app.launcher.components.shutdown();
}

#[cfg(test)]
mod tests {
    use super::Close;

    #[test]
    fn quit_is_destructive_and_enter_keeps_the_build() {
        let ctx = egui::Context::default();
        ctx.global_style_mut(|style| style.animation_time = 0.);
        let backend = super::Backend::new(vec![], None);
        let mut close = Close::Confirm;
        let mut frame = |events| {
            ctx.run_ui(
                egui::RawInput {
                    events,
                    ..Default::default()
                },
                |ui| close.show(ui.ctx(), &backend),
            )
        };
        frame(vec![]);
        let result = frame(vec![]);
        assert!(result.shapes.iter().any(|s| matches!(&s.shape, egui::Shape::Rect(r) if r.fill == egui::Color32::from_rgb(180, 35, 35))));
        frame(vec![egui::Event::Key {
            key: egui::Key::Enter,
            physical_key: None,
            pressed: true,
            repeat: false,
            modifiers: egui::Modifiers::NONE,
        }]);
        assert!(close == Close::Open);
    }

    #[test]
    fn repeated_window_close_never_confirms_on_the_users_behalf() {
        let mut close = Close::Open;
        assert!(close.request(0));
        assert!(!close.request(1));
        assert!(close == Close::Confirm);
        assert!(!close.request(1));
        assert!(close == Close::Confirm);
        close = Close::Stopping;
        assert!(!close.request(2));
        assert!(close == Close::Stopping);
        assert!(close.request(0));
    }
}
