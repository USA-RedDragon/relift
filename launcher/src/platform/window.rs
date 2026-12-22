//! Window hosting: how the event loop runs and how the surface is sized.
//! A desktop window owns its event loop and size; a browser page runs the
//! loop from callbacks and takes its size from the canvas.

use std::future::Future;
use winit::application::ApplicationHandler;
use winit::dpi::LogicalSize;
use winit::event_loop::EventLoop;
use winit::window::WindowAttributes;

#[cfg(not(target_arch = "wasm32"))]
pub use native::{attributes, graphics_unavailable, prepare, run, spawn_local};
#[cfg(target_arch = "wasm32")]
pub use web::{attributes, graphics_unavailable, prepare, run, spawn_local};

/// egui's dithering adds position-dependent noise of up to one level; its rounding differs between
/// GPU back ends, so where the same pixels must come out on every back end (the browser) it is off.
#[cfg(not(target_arch = "wasm32"))]
pub const DITHERING: bool = true;
#[cfg(target_arch = "wasm32")]
pub const DITHERING: bool = false;

/// Surface formats in order of preference; the first the surface offers wins.
#[cfg(not(target_arch = "wasm32"))]
pub const SURFACE_FORMATS: [wgpu::TextureFormat; 2] = [
    wgpu::TextureFormat::Bgra8Unorm,
    wgpu::TextureFormat::Rgba8Unorm,
];
/// A browser prefers RGBA, and anything else costs a copy per frame.
#[cfg(target_arch = "wasm32")]
pub const SURFACE_FORMATS: [wgpu::TextureFormat; 2] = [
    wgpu::TextureFormat::Rgba8Unorm,
    wgpu::TextureFormat::Bgra8Unorm,
];

#[cfg(not(target_arch = "wasm32"))]
mod native {
    use super::*;

    pub fn prepare() {}

    /// Desktop launch is a failed command when no graphics device is available.
    pub fn graphics_unavailable(detail: &str) {
        eprintln!("Graphics are unavailable: {detail}");
        #[cfg(not(target_os = "android"))]
        std::process::exit(1);
    }

    #[cfg(all(test, not(target_os = "android")))]
    #[test]
    fn graphics_unavailable_exits_with_failure() {
        const CHILD: &str = "RELIFT_GRAPHICS_FAILURE_TEST_CHILD";
        if std::env::var_os(CHILD).is_some() {
            graphics_unavailable("test adapter unavailable");
            return;
        }
        let child = relift_proc::command(std::env::current_exe().unwrap())
            .args([
                "--exact",
                "platform::window::native::graphics_unavailable_exits_with_failure",
                "--nocapture",
            ])
            .env(CHILD, "1")
            .output()
            .unwrap();
        assert!(String::from_utf8_lossy(&child.stderr)
            .contains("Graphics are unavailable: test adapter unavailable"));
        assert_eq!(child.status.code(), Some(1));
    }

    pub fn attributes(attrs: WindowAttributes, size: LogicalSize<u32>) -> WindowAttributes {
        attrs.with_inner_size(size)
    }

    /// Runs the loop to its end and hands the app back.
    pub fn run<A: ApplicationHandler>(el: EventLoop<()>, mut app: A) -> Option<A> {
        el.run_app(&mut app).expect("run");
        Some(app)
    }

    /// Finishes the future before returning: native start-up may block.
    pub fn spawn_local(task: impl Future<Output = ()> + 'static) {
        pollster::block_on(task);
    }
}

#[cfg(target_arch = "wasm32")]
mod web {
    use super::*;
    use winit::platform::web::{EventLoopExtWebSys, WindowAttributesExtWebSys};

    /// Panics reach the browser console.
    pub fn prepare() {
        console_error_panic_hook::set_once();
    }

    /// Report start-up failure in the page, without depending on the canvas or a GPU.
    pub fn graphics_unavailable(_detail: &str) {
        let Some(document) = web_sys::window().and_then(|window| window.document()) else {
            return;
        };
        if document.get_element_by_id("graphics-unavailable").is_some() {
            return;
        }
        if let (Some(body), Ok(message)) = (document.body(), document.create_element("p")) {
            message.set_id("graphics-unavailable");
            let _ = message.set_attribute("role", "alert");
            message.set_text_content(Some(
                "Graphics are unavailable in this browser. Try another browser or enable hardware acceleration.",
            ));
            let _ = body.append_child(&message);
        }
    }

    /// The canvas fills its page; the page's style gives the size.
    pub fn attributes(attrs: WindowAttributes, _: LogicalSize<u32>) -> WindowAttributes {
        attrs.with_append(true)
    }

    /// The browser owns the loop: the app lives on until the page closes.
    pub fn run<A: ApplicationHandler + 'static>(el: EventLoop<()>, app: A) -> Option<A> {
        el.spawn_app(app);
        None
    }

    pub fn spawn_local(task: impl Future<Output = ()> + 'static) {
        wasm_bindgen_futures::spawn_local(task);
    }
}
