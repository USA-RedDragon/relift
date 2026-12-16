//! The GameCube/Wii GPU front end (relift-gpu-flipper's [`Gpu`]) behind the
//! C ABI in `include/rlfl.h`: the runtime feeds it the gather pipe's bytes
//! and gets draws, EFB copies, tokens and finishes through a sink of callbacks.
//!
//! Only the glue lives here: every decision is in relift-gpu-flipper. Each
//! call catches a panic and reports it as an error; none unwinds into C.

use std::ffi::{CString, c_char, c_int, c_void};
use std::panic::{AssertUnwindSafe, catch_unwind};

use relift_gpu_flipper::gpu::{Copy, Draw, Event, Gpu};
use relift_gpu_flipper::shader::VERTEX_FLOATS;
use relift_gpu_flipper::vertex::Topology;

/// The version of this ABI; `rlfl.h`'s `RLFL_ABI` must equal it.
pub const ABI: u32 = 4;
/// `RLFL_MAPS`.
const MAPS: usize = 8;

const _: () = assert!(VERTEX_FLOATS == 32, "RLFL_VERTEX_FLOATS");

/// `rlfl_map`.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct RlflMap {
    pub used: u32,
    pub id: u64,
    pub width: u32,
    pub height: u32,
    pub rgba: *const u8,
    pub wrap_s: u8,
    pub wrap_t: u8,
    pub mag_linear: u8,
    pub min_linear: u8,
    /// Mip levels held in `rgba`, level 0 first (0 reads as 1).
    pub levels: u8,
}

impl Default for RlflMap {
    fn default() -> Self {
        RlflMap {
            used: 0,
            id: 0,
            width: 0,
            height: 0,
            rgba: std::ptr::null(),
            wrap_s: 0,
            wrap_t: 0,
            mag_linear: 0,
            min_linear: 0,
            levels: 0,
        }
    }
}

/// `rlfl_draw`.
#[repr(C)]
pub struct RlflDraw {
    pub key: u64,
    pub vert: *const u32,
    pub vert_words: usize,
    pub frag: *const u32,
    pub frag_words: usize,
    /// `rlfl_prim`: 0 triangles, 1 lines, 2 points.
    pub prim: c_int,
    pub vertices: *const f32,
    pub vertex_count: u32,
    pub regs: *const u32,
    pub regs_words: u32,
    pub maps: [RlflMap; MAPS],
    pub vp_x: f32,
    pub vp_y: f32,
    pub vp_w: f32,
    pub vp_h: f32,
    pub vp_near: f32,
    pub vp_far: f32,
    pub scissor: [u32; 4],
}

/// `rlfl_copy`.
#[repr(C)]
#[derive(Debug, Default, PartialEq, Eq)]
pub struct RlflCopy {
    pub dest: u32,
    pub to_texture: u32,
    pub src: [u32; 4],
    pub clear_color: u32,
    pub clear_alpha: u32,
    pub clear_z: u32,
    pub clear_rgba: u32,
    pub clear_zvalue: u32,
    pub frame: u64,
    pub pixel_format: u32,
    pub stride: u32,
    pub format: u32,
    pub depth: u32,
    pub intensity: u32,
    pub half_scale: u32,
    pub filter: [u32; 3],
    pub clamp: u32,
    pub gamma: u32,
    pub y_scale: u32,
    pub invert: u32,
    pub field: u32,
    pub pe_control: u32,
    pub gen_mode: u32,
}

/// `rlfl_sink`.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct RlflSink {
    pub user: *mut c_void,
    pub draw: Option<unsafe extern "C" fn(*mut c_void, *const RlflDraw)>,
    pub copy: Option<unsafe extern "C" fn(*mut c_void, *const RlflCopy)>,
    pub finish: Option<unsafe extern "C" fn(*mut c_void)>,
    pub token: Option<unsafe extern "C" fn(*mut c_void, u16, u32)>,
    pub feedback: Option<unsafe extern "C" fn(*mut c_void, u32, u32)>,
}

/// `rlfl`: the front end, main memory and the sink.
pub struct Rlfl {
    gpu: Gpu,
    mem: *const u8,
    mem_len: usize,
    sink: RlflSink,
    empty: Option<RlflEmptyFn>,
    error: CString,
}

/// RELIFT_GC_GX_TRACE: one line per draw with what decides its look: the TEV
/// stages (TREF, colour and alpha words), the texgens' XF words, each map's
/// registers, address and texel statistics, and the first vertex.
static XFB_COPIES: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(0);

fn trace_window() -> bool {
    use std::sync::OnceLock;
    static W: OnceLock<(u64, u64)> = OnceLock::new();
    let (lo, hi) = *W.get_or_init(|| {
        let v = std::env::var("RELIFT_GC_GX_TRACE").unwrap_or_default();
        let mut it = v.split(',').map(|x| x.parse::<u64>().ok());
        (
            it.next().flatten().unwrap_or(0),
            it.next().flatten().unwrap_or(u64::MAX),
        )
    });
    let n = XFB_COPIES.load(std::sync::atomic::Ordering::Relaxed);
    (lo..=hi).contains(&n)
}

fn trace_copy(c: &Copy) {
    use std::sync::atomic::Ordering::Relaxed;
    if !c.to_texture {
        XFB_COPIES.fetch_add(1, Relaxed);
    }
    if std::env::var_os("RELIFT_GC_GX_TRACE").is_some() {
        eprintln!(
            "gx copy #{} frame {}: to_texture {} dest {:#x} src {:?} clear {} color {:#x} z {:#x} format {} fmt {:#x}",
            XFB_COPIES.load(Relaxed),
            c.frame,
            c.to_texture,
            c.dest,
            c.src,
            c.clear_color,
            c.clear_rgba,
            c.clear_z_value,
            c.format,
            c.pixel_format
        );
    }
}

fn trace_draw(d: &Draw) {
    use std::sync::OnceLock;
    static ON: OnceLock<bool> = OnceLock::new();
    if !*ON.get_or_init(|| std::env::var_os("RELIFT_GC_GX_TRACE").is_some()) {
        return;
    }
    // RELIFT_GC_GX_TRACE=<from>,<to>: only while the count of XFB copies is in [from, to].
    if !trace_window() {
        return;
    }
    let bp = |r: usize| d.regs[0x1100 + r];
    let xf = |a: usize| d.regs[a];
    let nst = (bp(0) >> 10 & 0xF) + 1;
    eprintln!(
        "gx draw: {} vertices, genmode {:#x}, {} stage(s), texgen0 {:#x}, mtxidx {:#x}",
        d.vertices.len() / relift_gpu_flipper::shader::VERTEX_FLOATS,
        bp(0),
        nst,
        xf(0x1040),
        xf(0x1018)
    );
    for s in 0..nst as usize {
        eprintln!(
            "gx   stage {s}: tref {:#05x} color {:#08x} alpha {:#08x}",
            bp(0x28 + s / 2) >> (12 * (s % 2)) & 0xFFF,
            bp(0xC0 + 2 * s),
            bp(0xC1 + 2 * s)
        );
    }
    for (n, m) in d.maps.iter().enumerate() {
        let Some(m) = m else { continue };
        let (mut sum, mut mx) = ([0u64; 4], [0u8; 4]);
        for t in m.rgba.as_chunks::<4>().0 {
            for k in 0..4 {
                sum[k] += u64::from(t[k]);
                mx[k] = mx[k].max(t[k]);
            }
        }
        let cnt = (m.rgba.len() / 4).max(1) as u64;
        eprintln!(
            "gx   map {n}: {}x{} format {} addr {:#x} wrap {}/{} lin {}/{} mean rgba {}/{}/{}/{} max {:?}",
            m.map.width,
            m.map.height,
            m.map.format,
            m.map.addr,
            m.map.wrap_s,
            m.map.wrap_t,
            m.map.mag_linear,
            m.map.min_linear,
            sum[0] / cnt,
            sum[1] / cnt,
            sum[2] / cnt,
            sum[3] / cnt,
            mx
        );
    }
    eprintln!(
        "gx   chan: ambient {:#010x}/{:#010x} material {:#010x}/{:#010x} ctrl {:#x}/{:#x}/{:#x}/{:#x}",
        xf(0x100A),
        xf(0x100B),
        xf(0x100C),
        xf(0x100D),
        xf(0x100E),
        xf(0x100F),
        xf(0x1010),
        xf(0x1011)
    );
    let used = (0x100E..0x1012).fold(0u32, |m, a| {
        let v = xf(a);
        m | (v >> 2 & 0xF) | (v >> 11 & 0xF) << 4
    });
    for n in (0..8).filter(|n| used >> n & 1 != 0) {
        let l = |k: usize| xf(0x600 + 16 * n + k);
        eprintln!(
            "gx   light {n}: color {:#010x} cosatt {:?} distatt {:?} pos {:?} dir {:?}",
            l(3),
            [4, 5, 6].map(|k| f32::from_bits(l(k))),
            [7, 8, 9].map(|k| f32::from_bits(l(k))),
            [10, 11, 12].map(|k| f32::from_bits(l(k))),
            [13, 14, 15].map(|k| f32::from_bits(l(k)))
        );
    }
    let v = &d.vertices[..relift_gpu_flipper::shader::VERTEX_FLOATS.min(d.vertices.len())];
    eprintln!("gx   first vertex {v:?}");
}

fn c_draw(d: &Draw) -> RlflDraw {
    let mut maps = [RlflMap::default(); MAPS];
    for (out, m) in maps.iter_mut().zip(&d.maps) {
        if let Some(m) = m {
            *out = RlflMap {
                used: 1,
                id: m.id,
                width: m.map.width,
                height: m.map.height,
                rgba: m.rgba.as_ptr(),
                wrap_s: m.map.wrap_s,
                wrap_t: m.map.wrap_t,
                mag_linear: m.map.mag_linear.into(),
                min_linear: m.map.min_linear.into(),
                levels: m.levels,
            };
        }
    }
    let [vp_x, vp_y, vp_w, vp_h, vp_near, vp_far] = d.viewport;
    RlflDraw {
        key: d.programs.key,
        vert: d.programs.vert.as_ptr(),
        vert_words: d.programs.vert.len(),
        frag: d.programs.frag.as_ptr(),
        frag_words: d.programs.frag.len(),
        prim: match d.topology {
            Topology::Triangles => 0,
            Topology::Lines => 1,
            Topology::Points => 2,
        },
        vertices: d.vertices.as_ptr(),
        vertex_count: (d.vertices.len() / VERTEX_FLOATS) as u32,
        regs: d.regs.as_ptr(),
        regs_words: d.regs.len() as u32,
        maps,
        vp_x,
        vp_y,
        vp_w,
        vp_h,
        vp_near,
        vp_far,
        scissor: d.scissor,
    }
}

fn c_copy(c: &Copy) -> RlflCopy {
    RlflCopy {
        dest: c.dest,
        to_texture: c.to_texture.into(),
        src: c.src,
        clear_color: c.clear_color.into(),
        clear_alpha: c.clear_alpha.into(),
        clear_z: c.clear_z.into(),
        clear_rgba: c.clear_rgba,
        clear_zvalue: c.clear_z_value,
        frame: c.frame,
        pixel_format: c.pixel_format,
        stride: c.stride,
        format: c.format,
        depth: c.depth,
        intensity: c.intensity,
        half_scale: c.half_scale,
        filter: c.filter,
        clamp: c.clamp,
        gamma: c.gamma,
        y_scale: c.y_scale,
        invert: c.invert,
        field: c.field,
        pe_control: c.pe_control,
        gen_mode: c.gen_mode,
    }
}

/// The library's ABI version.
#[unsafe(no_mangle)]
pub extern "C" fn rlfl_abi() -> u32 {
    ABI
}

/// A new front end over `mem1` (`mem1_len` bytes the caller keeps alive),
/// calling `sink` (copied); NULL when `mem1` is NULL with a length.
///
/// # Safety
///
/// `mem1` points at `mem1_len` readable bytes for the front end's life;
/// `sink` is NULL or points at a valid `rlfl_sink` whose functions stay
/// callable with its `user`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rlfl_new(
    mem1: *const u8,
    mem1_len: usize,
    sink: *const RlflSink,
) -> *mut Rlfl {
    if mem1.is_null() && mem1_len != 0 {
        return std::ptr::null_mut();
    }
    let sink = if sink.is_null() {
        RlflSink {
            user: std::ptr::null_mut(),
            draw: None,
            copy: None,
            finish: None,
            token: None,
            feedback: None,
        }
    } else {
        // SAFETY: the caller passes a valid sink.
        unsafe { *sink }
    };
    Box::into_raw(Box::new(Rlfl {
        gpu: Gpu::default(),
        mem: mem1,
        mem_len: mem1_len,
        sink,
        empty: None,
        error: CString::default(),
    }))
}

/// Callback for a draw without output vertices (user, GEN_MODE, PE_CONTROL).
pub type RlflEmptyFn = unsafe extern "C" fn(*mut c_void, u32, u32);

/// Opt in to compact empty events instead of full draw callbacks.
///
/// # Safety
///
/// `g` is NULL or a live front end. `empty` must accept the sink user
/// pointer until replaced or the front end is freed.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rlfl_set_empty_sink(g: *mut Rlfl, empty: Option<RlflEmptyFn>) -> c_int {
    // SAFETY: the caller passes a live front end or NULL.
    let Some(g) = (unsafe { g.as_mut() }) else {
        return -1;
    };
    g.empty = empty;
    0
}

/// Chooses how the fragment programs made from now on reach the EFB
/// (`rlfl_pe`: 1 framebuffer fetch, 2 interlock, 3 ordered storage images);
/// 0, or -1 for an unknown mode or a NULL front end.
///
/// # Safety
///
/// `g` is NULL or came from `rlfl_new`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rlfl_set_pe(g: *mut Rlfl, mode: u32) -> c_int {
    use relift_gpu_flipper::shader::Pe;
    // SAFETY: the caller passes a live front end or NULL.
    let Some(g) = (unsafe { g.as_mut() }) else {
        return -1;
    };
    let pe = match mode {
        1 => Pe::Fetch,
        2 => Pe::Interlock,
        3 => Pe::Ordered,
        _ => return -1,
    };
    g.gpu.set_pe(pe);
    0
}

/// A host function giving the write stamp of physical main memory
/// [addr, addr + len): a value that changes whenever a byte of it is
/// written (the runtime's `rl_wstamp_arm`, which also starts watching it).
pub type RlflStampFn = unsafe extern "C" fn(user: *mut c_void, addr: u32, len: u32) -> u64;

/// Gives the front end the host's write stamps of main memory (`stamp` NULL:
/// none), so a texture drawn again unwritten is not read again; 0, or -1 for
/// a NULL front end.
///
/// # Safety
///
/// `g` is NULL or came from `rlfl_new`; `stamp` stays callable with `user`
/// for the front end's life.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rlfl_set_stamps(
    g: *mut Rlfl,
    stamp: Option<RlflStampFn>,
    user: *mut c_void,
) -> c_int {
    // SAFETY: the caller passes a live front end or NULL.
    let Some(g) = (unsafe { g.as_mut() }) else {
        return -1;
    };
    struct User(*mut c_void);
    // SAFETY: the host's function is called only from the front end's calls, on the caller's thread.
    unsafe impl Send for User {}
    let u = User(user);
    g.gpu.set_stamps(stamp.map(|f| {
        Box::new(move |addr: u32, len: usize| {
            let u = &u;
            // SAFETY: the caller keeps `stamp` callable with `user`.
            unsafe { f(u.0, addr, u32::try_from(len).unwrap_or(u32::MAX)) }
        }) as relift_gpu_flipper::Stamps
    }));
    0
}

/// Frees a front end (NULL is a no-op).
///
/// # Safety
///
/// `g` is NULL or came from `rlfl_new` and is not used again.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rlfl_free(g: *mut Rlfl) {
    if !g.is_null() {
        // SAFETY: `g` came from Box::into_raw in rlfl_new.
        drop(unsafe { Box::from_raw(g) });
    }
}

/// Feeds `n` stream bytes; 0, or -1 with the message in `rlfl_error`.
///
/// # Safety
///
/// `g` came from `rlfl_new`; `bytes` points at `n` readable bytes (or is
/// NULL with `n` 0). Only sink callbacks may change MEM1 during this call;
/// they must not change the input bytes or call `rlfl_write` or
/// `rlfl_free` on `g`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rlfl_write(g: *mut Rlfl, bytes: *const u8, n: usize) -> c_int {
    // SAFETY: the caller passes a live front end.
    let Some(g) = (unsafe { g.as_mut() }) else {
        return -1;
    };
    let bytes = if n == 0 {
        &[][..]
    } else {
        // SAFETY: `bytes` holds `n` readable bytes.
        unsafe { std::slice::from_raw_parts(bytes, n) }
    };
    let mem = || {
        if g.mem_len == 0 {
            &[][..]
        } else {
            // SAFETY: the caller keeps MEM1 alive. write_scoped drops this view before
            // each sink call, the only time during this write that MEM1 may change.
            unsafe { std::slice::from_raw_parts(g.mem, g.mem_len) }
        }
    };
    let sink = g.sink;
    let gpu = &mut g.gpu;
    let r = catch_unwind(AssertUnwindSafe(|| {
        let mut callback = g.empty.map(|f| {
            move |mode, pe| {
                // SAFETY: the callback accepts its sink user and two scalars.
                unsafe { f(sink.user, mode, pe) };
            }
        });
        let empty = callback.as_mut().map(|f| f as &mut dyn FnMut(u32, u32));
        gpu.write_scoped_empty(bytes, mem, empty, &mut |e| match e {
            Event::Draw(d) => {
                trace_draw(d);
                if let Some(f) = sink.draw {
                    let cd = c_draw(d);
                    // SAFETY: the sink's function takes its user and a draw valid during the call.
                    unsafe { f(sink.user, &cd) };
                }
            }
            Event::Copy(c) => {
                trace_copy(&c);
                if let Some(f) = sink.copy {
                    let cc = c_copy(&c);
                    // SAFETY: as above, for a copy.
                    unsafe { f(sink.user, &cc) };
                }
            }
            Event::Token { value, interrupt } => {
                if let Some(f) = sink.token {
                    // SAFETY: the sink's function takes its user and the token by value.
                    unsafe { f(sink.user, value, u32::from(interrupt)) };
                }
            }
            Event::Feedback(reg, value) => {
                if let Some(f) = sink.feedback {
                    // SAFETY: the sink accepts its user pointer and the two scalar register arguments.
                    unsafe { f(sink.user, u32::from(reg), value) };
                }
            }
            Event::Finish => {
                if let Some(f) = sink.finish {
                    // SAFETY: as above.
                    unsafe { f(sink.user) };
                }
            }
        })
    }));
    let msg = match r {
        Ok(Ok(())) => return 0,
        Ok(Err(f)) => f.to_string(),
        Err(p) => {
            // A panic left the decoder mid-command: start the stream afresh.
            g.gpu = Gpu::default();
            let why = p
                .downcast_ref::<&str>()
                .map(|s| s.to_string())
                .or_else(|| p.downcast_ref::<String>().cloned())
                .unwrap_or_default();
            format!("internal error: {why}")
        }
    };
    g.error = CString::new(msg.replace('\0', " ")).unwrap_or_default();
    -1
}

/// BP PE_CONTROL as of the last complete command, even when no draw followed it.
///
/// # Safety
///
/// `g` is null or a live front end outside any call to `rlfl_write`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rlfl_zcontrol(g: *const Rlfl) -> u32 {
    // SAFETY: the caller guarantees shared access to the front end.
    unsafe { g.as_ref() }.map_or(0, |g| g.gpu.state().bp[0x43])
}

/// The last error, or "".
///
/// # Safety
///
/// `g` came from `rlfl_new`; the string lives until the next `rlfl_write`
/// or `rlfl_free`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rlfl_error(g: *const Rlfl) -> *const c_char {
    // SAFETY: the caller passes a live front end.
    match unsafe { g.as_ref() } {
        Some(g) => g.error.as_ptr(),
        None => c"".as_ptr(),
    }
}

#[cfg(test)]
mod tests;
