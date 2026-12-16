//! Desktop diagnostics and the unwind boundary at the C ABI.
use super::{Copy, Draw};
use std::panic::{AssertUnwindSafe, catch_unwind};

pub(super) fn guard<T>(call: impl FnOnce() -> T) -> Result<T, String> {
    catch_unwind(AssertUnwindSafe(call)).map_err(|p| {
        let why = p
            .downcast_ref::<&str>()
            .copied()
            .or_else(|| p.downcast_ref::<String>().map(String::as_str))
            .unwrap_or_default();
        format!("internal error: {why}")
    })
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

pub(super) fn trace_copy(c: &Copy) {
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

pub(super) fn trace_draw(d: &Draw) {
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
