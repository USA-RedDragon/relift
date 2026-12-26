//! relift launcher: winit window rendering `Launcher` through egui-wgpu.
//! `--screenshot <file.png>` also writes the first settled frame and exits.
//! `--build-settings <project>` opens that project's Build settings first.

use std::cell::RefCell;
use std::rc::Rc;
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
    #[cfg(target_arch = "wasm32")]
    last_game_paint: Option<(f32, Vec<egui::epaint::ClippedShape>)>,
}

/// The default backends, or OpenGL alone when the default finds no adapter
/// (a browser with WebGPU exposed but no device behind it). The probe asks
/// without a surface, so the canvas keeps the context type the fallback needs.
async fn instance() -> wgpu::Instance {
    let first = wgpu::Instance::new(wgpu::InstanceDescriptor::new_without_display_handle());
    if first
        .request_adapter(&wgpu::RequestAdapterOptions::default())
        .await
        .is_ok()
    {
        return first;
    }
    let mut gl = wgpu::InstanceDescriptor::new_without_display_handle();
    gl.backends = wgpu::Backends::GL;
    wgpu::Instance::new(gl)
}

impl Gfx {
    fn resize(&mut self, size: winit::dpi::PhysicalSize<u32>) {
        self.config.width = size.width.max(1);
        self.config.height = size.height.max(1);
        self.surface.configure(&self.device, &self.config);
        #[cfg(target_arch = "wasm32")]
        {
            self.last_game_paint = None;
        }
    }

    async fn new(window: Arc<Window>, ctx: egui::Context, shot: bool) -> Result<Self, String> {
        let instance = instance().await;
        let surface = instance
            .create_surface(window.clone())
            .map_err(|e| format!("could not create the surface: {e}"))?;
        let adapter = instance
            .request_adapter(&wgpu::RequestAdapterOptions {
                compatible_surface: Some(&surface),
                ..Default::default()
            })
            .await
            .map_err(|e| format!("could not find a graphics adapter: {e}"))?;
        let (device, queue) = adapter
            .request_device(&wgpu::DeviceDescriptor {
                required_limits: adapter.limits(),
                ..Default::default()
            })
            .await
            .map_err(|e| format!("could not open the graphics device: {e}"))?;
        let size = window.inner_size();
        let mut config = surface
            .get_default_config(&adapter, size.width.max(1), size.height.max(1))
            .ok_or("the graphics adapter does not support this surface")?;
        let caps = surface.get_capabilities(&adapter);
        if let Some(format) = relift_launcher::platform::window::SURFACE_FORMATS
            .into_iter()
            .find(|f| caps.formats.contains(f))
        {
            config.format = format;
        }
        if shot {
            config.usage |= wgpu::TextureUsages::COPY_SRC;
        }
        surface.configure(&device, &config);
        let renderer = Renderer::new(
            &device,
            config.format,
            RendererOptions {
                dithering: relift_launcher::platform::window::DITHERING,
                ..RendererOptions::default()
            },
        );
        let state = egui_winit::State::new(ctx, egui::ViewportId::ROOT, &*window, None, None, None);
        eprintln!("adapter: {:?}", adapter.get_info());
        let path = relift_launcher::platform::present::GpuPath::of(adapter.get_info().backend);
        relift_launcher::platform::present::record(path);
        eprintln!("{}", path.diagnostics());
        Ok(Self {
            window,
            surface,
            config,
            device,
            queue,
            renderer,
            state,
            #[cfg(target_arch = "wasm32")]
            last_game_paint: None,
        })
    }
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
        let response = egui::Modal::new(egui::Id::unique("stop-builds"))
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

type GfxInit = Result<Gfx, String>;

struct App {
    #[cfg(target_os = "android")]
    native_keys: std::collections::VecDeque<egui::Key>,
    theme: Option<bool>,
    pads: Option<relift_launcher::Gamepads>,
    close: Close,
    gfx: Option<Gfx>,
    // Keep the window alive until its start-up result can be consumed on redraw,
    // even when it could not acquire a graphics surface.
    opening: Option<Arc<Window>>,
    slot: Rc<RefCell<Option<GfxInit>>>,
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
        let attrs = relift_launcher::platform::window::attributes(
            Window::default_attributes().with_title("relift"),
            self.size,
        );
        let window = Arc::new(el.create_window(attrs).expect("window"));
        self.opening = Some(window.clone());
        let (slot, ctx, shot) = (self.slot.clone(), self.ctx.clone(), self.shot.is_some());
        relift_launcher::platform::window::spawn_local(async move {
            let gfx = Gfx::new(window.clone(), ctx, shot).await;
            *slot.borrow_mut() = Some(gfx);
            window.request_redraw();
        });
    }

    fn redraw(&mut self, el: &ActiveEventLoop) {
        if self.gfx.is_none() {
            let result = self.slot.borrow_mut().take();
            match result {
                None => return,
                Some(Ok(mut gfx)) => {
                    gfx.resize(gfx.window.inner_size());
                    self.gfx = Some(gfx);
                    self.opening = None;
                }
                Some(Err(error)) => {
                    #[cfg(not(any(target_arch = "wasm32", target_os = "android")))]
                    self.launcher.components.shutdown();
                    relift_launcher::platform::window::graphics_unavailable(&error);
                    #[cfg(target_arch = "wasm32")]
                    self.launcher.components.shutdown();
                    el.exit();
                    return;
                }
            }
        }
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
            pads.poll(&self.ctx, &mut raw, self.launcher.program_running());
        }
        #[cfg(target_arch = "wasm32")]
        let input_changed = !raw.events.is_empty();
        let (launcher, backend) = (&mut self.launcher, &mut self.backend);
        backend.extra_libraries = launcher.extra_libraries().map(Into::into);
        sync_cli(launcher, backend);
        let mut out = self.ctx.run_ui(raw, |ui| {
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
        #[cfg(target_arch = "wasm32")]
        {
            // Keep the RAF tick for controller polling and async UI work, but
            // do not tessellate or present an unchanged game view. Frame and
            // overlay contents change through textures_delta; geometry and UI
            // changes (including fullscreen) change the shapes or scale.
            use relift_launcher::platform::picture::same_shapes;
            if launcher.program_running() {
                let unchanged = g.last_game_paint.as_ref().is_some_and(|(scale, shapes)| {
                    *scale == out.pixels_per_point && same_shapes(shapes, &out.shapes)
                });
                if unchanged && !input_changed && out.textures_delta.is_empty() {
                    g.window.request_redraw();
                    return;
                }
                if !unchanged {
                    g.last_game_paint = Some((out.pixels_per_point, out.shapes.clone()));
                }
            } else {
                g.last_game_paint = None;
            }
        }
        relift_launcher::platform::picture::upload_textures(
            &mut g.renderer,
            &g.device,
            &g.queue,
            &mut out.textures_delta,
        );
        let mut prims = self.ctx.tessellate(out.shapes, out.pixels_per_point);
        let sd = ScreenDescriptor {
            size_in_pixels: [g.config.width, g.config.height],
            pixels_per_point: out.pixels_per_point,
        };
        relift_launcher::platform::picture::prepare(
            &mut prims,
            &mut g.renderer,
            &g.device,
            &g.queue,
            g.config.format,
            &sd,
        );
        let frame = match g.surface.get_current_texture() {
            wgpu::CurrentSurfaceTexture::Success(f)
            | wgpu::CurrentSurfaceTexture::Suboptimal(f) => f,
            _ => {
                g.surface.configure(&g.device, &g.config);
                relift_launcher::platform::picture::free_textures(
                    &mut g.renderer,
                    &mut out.textures_delta,
                );
                #[cfg(target_arch = "wasm32")]
                {
                    g.last_game_paint = None;
                }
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
        g.queue.present(frame);
        relift_launcher::platform::picture::free_textures(&mut g.renderer, &mut out.textures_delta);
        if launcher.presented() {
            el.exit();
            return;
        }
        self.frames += 1;
        if let (Some(b), Some(path)) = (buf, self.shot.clone()) {
            let slice = b.slice(..);
            slice.map_async(wgpu::MapMode::Read, |r| r.expect("map"));
            g.device
                .poll(wgpu::PollType::wait_indefinitely())
                .expect("poll");
            let data = slice.get_mapped_range().expect("mapped screenshot");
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
        if self.gfx.is_none() && self.opening.is_none() {
            self.init(el);
        }
    }

    #[cfg(target_os = "android")]
    fn suspended(&mut self, _: &ActiveEventLoop) {
        self.gfx = None;
        self.opening = None;
        self.slot.borrow_mut().take();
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
                    g.resize(s);
                }
            }
            #[cfg(target_arch = "wasm32")]
            WindowEvent::Occluded(false) => {
                if let Some(g) = self.gfx.as_mut() {
                    g.last_game_paint = None;
                }
            }
            WindowEvent::RedrawRequested => self.redraw(el),
            _ => {}
        }
    }
}

#[cfg(not(target_os = "android"))]
fn main() {
    #[cfg(not(target_arch = "wasm32"))]
    if let Some(result) =
        relift_launcher::screenfx_install_command(std::env::args_os().skip(1), || {
            relift_launcher::Manager::desktop(
                relift_launcher::default_components_root(),
                None,
                false,
            )
        })
    {
        match result {
            Ok(path) => println!("Installed ScreenFX: {}", path.display()),
            Err(why) => {
                eprintln!("Could not install ScreenFX: {why}");
                std::process::exit(1);
            }
        }
        return;
    }
    // Keep this before staging, backend creation, downloads, and the window loop:
    // the standalone Windows executable has no adjacent license directory.
    if std::env::args_os().nth(1).as_deref() == Some(std::ffi::OsStr::new("--licenses")) {
        use std::io::Write;
        let mut out = std::io::stdout().lock();
        for (name, text) in [
            ("NOTICE", include_str!("../NOTICE")),
            ("COPYING", include_str!("../COPYING")),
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
        if let Err(e) = out.write_all(include_bytes!(concat!(
            env!("OUT_DIR"),
            "/launcher-dependency-notices.txt"
        ))) {
            eprintln!("Could not print licenses: {e}");
            std::process::exit(1);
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

fn sync_cli(launcher: &mut Launcher, backend: &mut Backend) {
    backend.select_cli(&launcher.components);
    if launcher.relift.as_deref() != backend.cli() {
        launcher.relift = backend.cli().map(Into::into);
    }
}

fn run(#[cfg(target_os = "android")] app: winit::platform::android::activity::AndroidApp) {
    relift_launcher::platform::window::prepare();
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
    let profile = relift_launcher::platform::profile::CURRENT;
    let cli = cli.or_else(|| profile.cli.map(Into::into));
    let mut backend = Backend::startup(
        paths,
        cli,
        profile.library,
        relift_launcher::default_library_root(),
    );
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
    // Web redraws are already paced by requestAnimationFrame. Poll would
    // additionally spin winit's scheduler between them.
    #[cfg(target_arch = "wasm32")]
    el.set_control_flow(ControlFlow::Wait);
    #[cfg(not(target_arch = "wasm32"))]
    el.set_control_flow(ControlFlow::Poll);
    let mut launcher = Launcher::default();
    let services = relift_launcher::platform::services();
    if let Some(builder) = services.builder.clone() {
        backend.use_builder(builder, services.files.clone());
    }
    let native_components = services.builder.is_none() && profile.cli.is_none();
    launcher.set_services(services);
    launcher.library_root = backend.paths().first().cloned();
    let index = components_index.or_else(|| {
        std::env::var("RELIFT_COMPONENTS_INDEX")
            .ok()
            .filter(|v| !v.is_empty())
    });
    if native_components {
        let root = components_dir.or_else(relift_launcher::default_components_root);
        launcher.components = relift_launcher::Manager::desktop(root, index.as_deref(), preview);
    }
    launcher.restore_preferences();
    // --build-settings needs the installed CLI before the first redraw.
    sync_cli(&mut launcher, &mut backend);
    if native_components {
        launcher.start_checks(index.as_deref());
    }
    if let Some(project) = &build_settings {
        launcher.open_build_settings(project);
    }

    let app = App {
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
        opening: None,
        slot: Rc::default(),
        ctx: egui::Context::default(),
        launcher,
        backend,
        shot,
        size,
        frames: 0,
    };
    if let Some(mut app) = relift_launcher::platform::window::run(el, app) {
        // Downloads stop here and keep their partial files, so the next start resumes them.
        app.launcher.components.shutdown();
    }
}

#[cfg(test)]
mod tests {
    use super::Close;

    #[test]
    fn startup_selects_the_installed_cli_before_the_first_frame() {
        let root = tempfile::tempdir().unwrap();
        let dir = root.path().join("relift-cli-linux-x64/1.0.0");
        std::fs::create_dir_all(&dir).unwrap();
        relift_cache::write_if_changed(
            &dir.join("component.json"),
            br#"{"size":3,"kind":"cli","title":"CLI"}"#,
        )
        .unwrap();
        let exe = dir.join("relift-linux-x64");
        let startup = |cli| {
            let mut backend = super::Backend::new(vec![], cli);
            let mut launcher = super::Launcher::default();
            launcher.components =
                relift_launcher::Manager::desktop(Some(root.path().into()), None, false);
            launcher.components.set_host("linux-x64");
            super::sync_cli(&mut launcher, &mut backend);
            assert_eq!(launcher.relift.as_deref(), backend.cli());
            launcher.relift
        };
        assert_eq!(startup(None), None);
        relift_cache::write_if_changed(&exe, b"cli").unwrap();
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            assert_eq!(startup(None), None);
            std::fs::set_permissions(&exe, std::fs::Permissions::from_mode(0o700)).unwrap();
        }
        assert_eq!(startup(None), Some(exe));
        let custom = std::env::current_exe().unwrap();
        assert_eq!(startup(Some(custom.clone())), Some(custom));
    }

    #[test]
    fn quit_is_destructive_and_enter_keeps_the_build() {
        let ctx = egui::Context::default();
        ctx.global_style_mut(|style| style.animation_time = 0.);
        let backend = super::Backend::new(vec![], None);
        let mut close = Close::Confirm;
        let mut frame = |events| {
            let mut out = ctx.run_ui(
                egui::RawInput {
                    events,
                    ..Default::default()
                },
                |ui| close.show(ui.ctx(), &backend),
            );
            out.textures_delta.clear();
            out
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
