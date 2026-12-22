//! Screen shaders behind a C ABI (`include/rlsfx.h`): the runtime's window
//! stage runs a shader preset in the slang preset format (a `.slangp` file
//! and the `.slang` passes, textures and parameters it names) as the last
//! step before the window shows the picture.
//!
//! The presets are the player's own files, or relift's built-in looks
//! ([`LOOKS`]). librashader (MPL-2.0, linked unmodified) parses the preset,
//! compiles each pass to SPIR-V with glslang inside the process (no JIT, no
//! library loaded at run time) and records the passes into the caller's
//! Vulkan command buffer on the caller's own device and queue. It keeps the
//! frame history and feedback images a preset asks for.
//!
//! Every call catches a panic and reports it as an error; none unwinds into
//! C. A chain is used by one thread at a time.

use std::ffi::{CStr, c_char, c_int, c_void};
use std::panic::{AssertUnwindSafe, catch_unwind};
use std::path::{Path, PathBuf};

use librashader::presets::ShaderFeatures;
use librashader::runtime::vk::{
    FilterChain, FilterChainOptions, FrameOptions, VulkanImage, VulkanInstance,
};
use librashader::runtime::{FilterChainParameters, Size, Viewport};

/// The version of this ABI; `rlsfx.h`'s `RLSFX_ABI` must equal it.
pub const ABI: u32 = 1;

/// Bundled presets. The first file is always the preset. See looks/README.md
/// for upstream revisions and licenses; each MIT pass retains its notice.
struct Look {
    name: &'static CStr,
    label: &'static CStr,
    files: &'static [(&'static str, &'static str)],
}

macro_rules! look {
    ($id:literal, $label:literal, $($file:literal),+ $(,)?) => {
        Look {
            name: match CStr::from_bytes_with_nul(concat!($id, "\0").as_bytes()) {
                Ok(name) => name,
                Err(_) => panic!("invalid look name"),
            },
            label: $label,
            files: &[
                (concat!($id, ".slangp"), include_str!(concat!("../looks/", $id, "/", $id, ".slangp"))),
                $(($file, include_str!(concat!("../looks/", $id, "/", $file)))),+,
            ],
        }
    };
}

const LOOKS: &[Look] = &[
    look!("scanlines", c"Scanlines (relift)", "scanlines.slang"),
    look!("xbr", c"xBR Level 2", "xbr-lv2-standalone.slang"),
    look!("hq2x", c"HQ2x (Halphon)", "hq2x-halphon.slang"),
    look!(
        "scalefx",
        c"ScaleFX",
        "scalefx-pass0.slang",
        "scalefx-pass1.slang",
        "scalefx-pass2.slang",
        "scalefx-pass3.slang",
        "scalefx-pass4.slang"
    ),
    look!("crt-lottes", c"CRT (Lottes)", "crt-lottes.slang"),
    look!("lcd3x", c"LCD grid (LCD3x)", "lcd3x.slang"),
];

/// The Vulkan objects of the caller (`rlsfx_vulkan` in `rlsfx.h`).
#[repr(C)]
pub struct RlsfxVulkan {
    pub instance: u64,
    pub physical_device: u64,
    pub device: u64,
    pub queue: u64,
    pub get_instance_proc_addr: *const c_void,
}

/// An image (`rlsfx_image`): a `VkImage`, its `VkFormat` and size.
#[repr(C)]
pub struct RlsfxImage {
    pub image: u64,
    pub format: u32,
    pub width: u32,
    pub height: u32,
}

/// A loaded preset on one device.
pub struct Rlsfx {
    chain: FilterChain,
    passes: u32,
    first_frame: bool,
}

/// Writes `msg` into the caller's buffer `why` of `n` bytes, cut and NUL
/// terminated.
///
/// # Safety
///
/// `why` is NULL or points to `n` writable bytes.
unsafe fn tell(why: *mut c_char, n: usize, msg: &str) {
    if why.is_null() || n == 0 {
        return;
    }
    let b = msg.as_bytes();
    let k = b.len().min(n - 1);
    unsafe {
        std::ptr::copy_nonoverlapping(b.as_ptr(), why.cast::<u8>(), k);
        *why.add(k) = 0;
    }
}

fn panic_text(p: &(dyn std::any::Any + Send)) -> String {
    p.downcast_ref::<&str>()
        .map(|s| (*s).to_string())
        .or_else(|| p.downcast_ref::<String>().cloned())
        .unwrap_or_else(|| "a panic".to_string())
}

/// The error text of librashader's error and its causes, on one line.
fn chain_text(e: &dyn std::error::Error) -> String {
    let mut s = e.to_string();
    let mut src = e.source();
    while let Some(c) = src {
        let t = c.to_string();
        if !s.contains(&t) {
            s.push_str(": ");
            s.push_str(&t);
        }
        src = c.source();
    }
    let s = s.replace("DebugLog:", "");
    s.split_whitespace().collect::<Vec<_>>().join(" ")
}

/// An unwrapped `.slang` is a single nearest-sampled pass. Keep its actual
/// path for relative #includes; never write next to the player's shader.
fn standalone(path: &Path) -> librashader::presets::ShaderPreset {
    use librashader::presets::{PassConfig, PassMeta, Scale2D, ScaleType, Scaling, ShaderPreset};
    let axis = Scaling {
        scale_type: ScaleType::Viewport,
        factor: Default::default(),
    };
    ShaderPreset {
        pass_count: 1,
        passes: vec![PassConfig {
            path: path.into(),
            meta: PassMeta {
                id: 0,
                alias: None,
                filter: librashader::FilterMode::Nearest,
                wrap_mode: librashader::WrapMode::ClampToEdge,
                frame_count_mod: 0,
                srgb_framebuffer: false,
                float_framebuffer: false,
                mipmap_input: false,
                scaling: Scale2D {
                    valid: true,
                    x: axis.clone(),
                    y: axis,
                },
            },
        }],
        textures: Vec::new(),
        parameters: Vec::new(),
        features: ShaderFeatures::NONE,
    }
}

/// Loads `preset` on the caller's device.
///
/// # Errors
///
/// The preset is missing or malformed, a pass does not compile, or the
/// device refuses an object; the text says which.
///
/// # Safety
///
/// `vk` names live Vulkan objects of one device, and its
/// `get_instance_proc_addr` is that instance's `vkGetInstanceProcAddr`.
pub unsafe fn load(vk: &RlsfxVulkan, preset: &Path) -> Result<Rlsfx, String> {
    use librashader::runtime::vk::error::FilterChainError;
    if vk.get_instance_proc_addr.is_null() {
        return Err("no vkGetInstanceProcAddr".into());
    }
    if !preset.is_file() {
        return Err(format!("{}: no such preset file", preset.display()));
    }
    let gipa: ash::vk::PFN_vkGetInstanceProcAddr =
        unsafe { std::mem::transmute(vk.get_instance_proc_addr) };
    use ash::vk::Handle;
    let objects = VulkanInstance {
        device: ash::vk::Device::from_raw(vk.device),
        instance: ash::vk::Instance::from_raw(vk.instance),
        physical_device: ash::vk::PhysicalDevice::from_raw(vk.physical_device),
        get_instance_proc_addr: Some(gipa),
        queue: Some(ash::vk::Queue::from_raw(vk.queue)),
    };
    let options = FilterChainOptions {
        frames_in_flight: 3,
        force_no_mipmaps: false,
        use_dynamic_rendering: false,
        disable_cache: true,
    };
    let chain = unsafe {
        if preset.extension().is_some_and(|s| s == "slang") {
            FilterChain::load_from_preset::<VulkanInstance, FilterChainError>(
                standalone(preset),
                objects,
                Some(&options),
            )
        } else {
            FilterChain::load_from_path::<VulkanInstance, FilterChainError>(
                preset,
                ShaderFeatures::NONE,
                objects,
                Some(&options),
            )
        }
    }
    .map_err(|e| chain_text(&e))?;
    let passes = chain.parameters().passes_enabled() as u32;
    if passes == 0 {
        return Err("preset has no shader passes".into());
    }
    Ok(Rlsfx {
        chain,
        passes,
        first_frame: true,
    })
}

impl Rlsfx {
    /// The number of passes the preset runs.
    #[must_use]
    pub fn passes(&self) -> u32 {
        self.passes
    }

    /// Records the preset into `cmd`: `input` in `SHADER_READ_ONLY_OPTIMAL`,
    /// `output` in `COLOR_ATTACHMENT_OPTIMAL` (it stays so).
    ///
    /// # Errors
    ///
    /// The device refuses an object; the text says which.
    ///
    /// # Safety
    ///
    /// `cmd` is a command buffer of the chain's device being recorded; both
    /// images are live images of that device with the usages above.
    pub unsafe fn frame(
        &mut self,
        cmd: u64,
        input: &RlsfxImage,
        output: &RlsfxImage,
        frame: u64,
    ) -> Result<(), String> {
        use ash::vk::Handle;
        let img = |i: &RlsfxImage| VulkanImage {
            image: ash::vk::Image::from_raw(i.image),
            size: Size::new(i.width, i.height),
            format: ash::vk::Format::from_raw(i.format as i32),
        };
        let out = img(output);
        let viewport =
            Viewport::new_render_target_sized_origin(out, None).map_err(|e| chain_text(&e))?;
        let opts = FrameOptions {
            frame_direction: 1,
            clear_history: self.first_frame,
            ..FrameOptions::default()
        };
        unsafe {
            self.chain.frame(
                &img(input),
                &viewport,
                ash::vk::CommandBuffer::from_raw(cmd),
                frame as usize,
                Some(&opts),
            )
        }
        .map_err(|e| chain_text(&e))?;
        self.first_frame = false;
        Ok(())
    }
}

/// Writes the files of relift's look `name` into `dir`; the preset's path.
///
/// # Errors
///
/// No such look, or the files cannot be written.
pub fn write_look(dir: &Path, name: &str) -> Result<PathBuf, String> {
    let look = LOOKS
        .iter()
        .find(|look| look.name.to_bytes() == name.as_bytes())
        .ok_or_else(|| format!("relift has no look named {name}"))?;
    let d = dir.join(name);
    std::fs::create_dir_all(&d).map_err(|e| format!("{}: {e}", d.display()))?;
    let copy = ("copy.slang", include_str!("../looks/copy.slang"));
    let copies = matches!(name, "hq2x" | "scalefx").then_some(&copy);
    for (f, text) in look.files.iter().chain(copies) {
        let p = d.join(f);
        if std::fs::read_to_string(&p).ok().as_deref() != Some(*text) {
            #[allow(clippy::disallowed_methods)]
            std::fs::write(&p, text).map_err(|e| format!("{}: {e}", p.display()))?;
        }
    }
    Ok(d.join(look.files[0].0))
}

/// `RLSFX_ABI` of the library.
#[unsafe(no_mangle)]
pub extern "C" fn rlsfx_abi() -> u32 {
    ABI
}

/// The number of relift's own looks.
#[unsafe(no_mangle)]
pub extern "C" fn rlsfx_look_count() -> u32 {
    LOOKS.len() as u32
}

/// The name of look `i` (a static NUL-terminated string), or NULL.
#[unsafe(no_mangle)]
pub extern "C" fn rlsfx_look_name(i: u32) -> *const c_char {
    LOOKS
        .get(i as usize)
        .map_or(std::ptr::null(), |look| look.name.as_ptr())
}

/// The menu label of look `i`, or NULL.
#[unsafe(no_mangle)]
pub extern "C" fn rlsfx_look_label(i: u32) -> *const c_char {
    LOOKS
        .get(i as usize)
        .map_or(std::ptr::null(), |look| look.label.as_ptr())
}

/// Writes look `name` into folder `dir` and puts its preset's path in
/// `out` (`n` bytes). 1 on success, else 0 with the reason in `out`.
///
/// # Safety
///
/// `dir` and `name` are NUL-terminated strings; `out` points to `n` bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rlsfx_look_write(
    dir: *const c_char,
    name: *const c_char,
    out: *mut c_char,
    n: usize,
) -> c_int {
    let r = catch_unwind(|| {
        if dir.is_null() || name.is_null() {
            return Err("no folder or name".to_string());
        }
        let (d, nm) = unsafe { (CStr::from_ptr(dir), CStr::from_ptr(name)) };
        let d = d.to_str().map_err(|_| "the folder name is not UTF-8")?;
        let nm = nm.to_str().map_err(|_| "the look name is not UTF-8")?;
        write_look(Path::new(d), nm).map(|p| p.to_string_lossy().into_owned())
    });
    let r = r.unwrap_or_else(|p| Err(panic_text(&*p)));
    unsafe {
        match r {
            Ok(p) => {
                if p.len() >= n {
                    tell(out, n, "the path is too long");
                    return 0;
                }
                tell(out, n, &p);
                1
            }
            Err(e) => {
                tell(out, n, &e);
                0
            }
        }
    }
}

/// Loads `preset` on the caller's device; NULL with the reason in `why`
/// (`n` bytes) when it cannot. The library submits the uploads of the
/// preset's textures to `vk->queue` and waits for them.
///
/// # Safety
///
/// `vk` points to live objects of one device; `preset` is a NUL-terminated
/// path; `why` is NULL or points to `n` bytes. No other thread uses the
/// queue meanwhile.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rlsfx_new(
    vk: *const RlsfxVulkan,
    preset: *const c_char,
    why: *mut c_char,
    n: usize,
) -> *mut Rlsfx {
    let r = catch_unwind(AssertUnwindSafe(|| {
        if vk.is_null() || preset.is_null() {
            return Err("no device or preset".to_string());
        }
        let (vk, p) = unsafe { (&*vk, CStr::from_ptr(preset)) };
        let p = p
            .to_str()
            .map_err(|_| "the preset path is not UTF-8".to_string())?;
        unsafe { load(vk, Path::new(p)) }
    }));
    match r.unwrap_or_else(|p| Err(panic_text(&*p))) {
        Ok(c) => Box::into_raw(Box::new(c)),
        Err(e) => {
            unsafe { tell(why, n, &e) };
            std::ptr::null_mut()
        }
    }
}

/// The number of passes of chain `c`.
///
/// # Safety
///
/// `c` is NULL or from `rlsfx_new`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rlsfx_passes(c: *const Rlsfx) -> u32 {
    unsafe { c.as_ref() }.map_or(0, Rlsfx::passes)
}

/// Records chain `c` into `cmd`, from `input` (in
/// `SHADER_READ_ONLY_OPTIMAL`, sampled usage) to all of `output` (in
/// `COLOR_ATTACHMENT_OPTIMAL`, colour attachment usage; it stays in that
/// layout). `frame` counts the frames shown. 1 on success, else 0 with the
/// reason in `why`.
///
/// # Safety
///
/// `c` is from `rlsfx_new`; `cmd` is a command buffer of its device being
/// recorded; the images are live images of that device; `why` is NULL or
/// points to `n` bytes. The objects the chain records stay in use until the
/// GPU has finished the command buffer three frames later.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rlsfx_frame(
    c: *mut Rlsfx,
    cmd: u64,
    input: *const RlsfxImage,
    output: *const RlsfxImage,
    frame: u64,
    why: *mut c_char,
    n: usize,
) -> c_int {
    let r = catch_unwind(AssertUnwindSafe(|| {
        let (Some(c), Some(i), Some(o)) =
            (unsafe { c.as_mut() }, unsafe { input.as_ref() }, unsafe {
                output.as_ref()
            })
        else {
            return Err("no chain or image".to_string());
        };
        unsafe { c.frame(cmd, i, o, frame) }
    }));
    match r.unwrap_or_else(|p| Err(panic_text(&*p))) {
        Ok(()) => 1,
        Err(e) => {
            unsafe { tell(why, n, &e) };
            0
        }
    }
}

/// Frees chain `c` (NULL is fine). The caller waits until the GPU has
/// finished every command buffer that recorded it.
///
/// # Safety
///
/// `c` is NULL or from `rlsfx_new`, not used after.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rlsfx_free(c: *mut Rlsfx) {
    if !c.is_null() {
        let b = unsafe { Box::from_raw(c) };
        let _ = catch_unwind(AssertUnwindSafe(move || drop(b)));
    }
}
