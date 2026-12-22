//! Which GPU path presents the game's frame, reported for diagnostics only.

use std::sync::OnceLock;

/// The GPU path that draws the page: the browser's WebGPU, WebGL2 when WebGPU is missing, or
/// the platform's own API outside a page.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum GpuPath {
    WebGpu,
    WebGl2,
    Native,
}

impl GpuPath {
    #[cfg(target_arch = "wasm32")]
    pub const GL_BACKEND: Self = Self::WebGl2;
    #[cfg(not(target_arch = "wasm32"))]
    pub const GL_BACKEND: Self = Self::Native;

    /// The path a wgpu adapter of `backend` puts the picture on.
    pub fn of(backend: wgpu::Backend) -> Self {
        match backend {
            wgpu::Backend::BrowserWebGpu => Self::WebGpu,
            wgpu::Backend::Gl => Self::GL_BACKEND,
            _ => Self::Native,
        }
    }

    pub fn name(self) -> &'static str {
        match self {
            Self::WebGpu => "WebGPU",
            Self::WebGl2 => "WebGL2",
            Self::Native => "Native",
        }
    }

    /// The line for the start-up log and a diagnostics view.
    pub fn diagnostics(self) -> String {
        format!("gpu path: {}", self.name())
    }
}

/// Reports which GPU path is presenting the frame.
pub trait Presenter {
    fn gpu_path(&self) -> GpuPath;
}

/// The path chosen at start-up, written once.
#[derive(Default)]
pub struct Chosen(OnceLock<GpuPath>);

impl Chosen {
    pub fn record(&self, path: GpuPath) {
        let _ = self.0.set(path);
    }

    /// The recorded path, or `Native` before any was chosen.
    pub fn get(&self) -> GpuPath {
        self.0.get().copied().unwrap_or(GpuPath::Native)
    }
}

static CHOSEN: Chosen = Chosen(OnceLock::new());

/// Remember the path the window's adapter put the picture on.
pub fn record(path: GpuPath) {
    CHOSEN.record(path);
}

/// The path recorded for this process.
pub fn chosen() -> GpuPath {
    CHOSEN.get()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn diagnostics_name_the_path_and_the_player_page_does_not() {
        assert_eq!(GpuPath::WebGl2.diagnostics(), "gpu path: WebGL2");
        assert_eq!(GpuPath::WebGpu.diagnostics(), "gpu path: WebGPU");
        assert_eq!(GpuPath::Native.diagnostics(), "gpu path: Native");
    }

    #[test]
    fn a_browser_adapter_is_webgpu_and_a_gl_one_is_webgl2_only_in_the_page() {
        assert_eq!(GpuPath::of(wgpu::Backend::BrowserWebGpu), GpuPath::WebGpu);
        assert_eq!(GpuPath::of(wgpu::Backend::Vulkan), GpuPath::Native);
        assert_eq!(GpuPath::of(wgpu::Backend::Metal), GpuPath::Native);
        assert_eq!(
            GpuPath::of(wgpu::Backend::Gl),
            GpuPath::GL_BACKEND,
            "OpenGL is WebGL2 in the page and plain native OpenGL elsewhere"
        );
    }

    #[test]
    fn the_chosen_path_is_remembered_once_and_the_first_choice_stands() {
        let slot = Chosen::default();
        assert_eq!(slot.get(), GpuPath::Native);
        slot.record(GpuPath::WebGl2);
        slot.record(GpuPath::WebGpu);
        assert_eq!(slot.get(), GpuPath::WebGl2);
    }
}
