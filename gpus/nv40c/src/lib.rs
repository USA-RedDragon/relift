//! The NV40 shader translator behind a C ABI (`include/rlnv40.h`), so the
//! PS3 runtime translates the RSX programs a program draws with. Every
//! call catches a panic and reports it as an error; none unwinds into C.

use std::ffi::{c_char, c_int};
use std::panic::{AssertUnwindSafe, catch_unwind};

use relift_gpu_nv40::{Options, fp, translate_fp, translate_vp, vp};

/// The version of this ABI; `rlnv40.h`'s `RLNV40_ABI` must equal it.
pub const ABI: u32 = 1;

/// The upload slots of the vertex program memory.
const VP_SLOTS: usize = 512;

/// FNV-1a, 64 bits.
const FNV_BASIS: u64 = 0xcbf2_9ce4_8422_2325;
const FNV_PRIME: u64 = 0x0000_0100_0000_01b3;

/// `rlnv40_in` of `rlnv40.h`.
#[repr(C)]
pub struct RlNv40In {
    pub stage: u32,
    pub slots: *const u32,
    pub start: u32,
    pub bytes: *const u8,
    pub nbytes: u32,
    pub control: u32,
    pub colors: u32,
}

/// `rlnv40_out` of `rlnv40.h`.
#[repr(C)]
pub struct RlNv40Out {
    pub words: *mut u32,
    pub nwords: u32,
    pub nbytes: u32,
    pub ninsts: u32,
    pub textures: u32,
    pub flags: u32,
}

/// What a translation gives besides the module.
#[derive(Default)]
struct Facts {
    nbytes: u32,
    ninsts: u32,
    textures: u32,
    flags: u32,
    key: u64,
}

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

/// The vertex program from slot `start` through its last instruction.
fn vertex(slots: &[u32], start: u32) -> Result<(Vec<u32>, Facts), String> {
    let mut bytes = Vec::new();
    let mut ninsts = 0;
    let mut s = start as usize;
    loop {
        if s >= VP_SLOTS {
            return Err(format!(
                "the vertex program from slot {start} has no last instruction"
            ));
        }
        let w: [u32; 4] = core::array::from_fn(|k| slots[4 * s + k]);
        let i = vp::decode_inst(w).map_err(|e| format!("vertex slot {s}: {e}"))?;
        for x in w {
            bytes.extend_from_slice(&x.to_be_bytes());
        }
        ninsts += 1;
        s += 1;
        if i.last {
            break;
        }
    }
    let p = vp::decode(&bytes).map_err(|e| e.to_string())?;
    let o = Options {
        vp_base_slot: start,
        ..Options::default()
    };
    let spv = translate_vp(&p, &o).map_err(|e| e.to_string())?;
    Ok((
        spv,
        Facts {
            ninsts,
            ..Facts::default()
        },
    ))
}

/// The bytes a fragment program spans, the texture units it samples and
/// whether it reads WPOS, by the walk `fp::decode` makes.
fn fragment_extent(bytes: &[u8]) -> Result<Facts, String> {
    let mut f = Facts {
        key: FNV_BASIS,
        ..Facts::default()
    };
    let mut pos = 0usize;
    loop {
        if pos + 16 > bytes.len() {
            return Err("the fragment program has no end before its memory ends".into());
        }
        let w: [u32; 4] = core::array::from_fn(|k| {
            let c = &bytes[pos + 4 * k..pos + 4 * k + 4];
            u32::from_be_bytes([c[0], c[1], c[2], c[3]]).rotate_left(16)
        });
        let i = fp::decode_inst(w);
        for x in &bytes[pos..pos + 16] {
            f.key = (f.key ^ u64::from(*x)).wrapping_mul(FNV_PRIME);
        }
        pos += 16;
        if !i.flow {
            if (0..3).any(|k| i.src[k].file == fp::FILE_CONST) {
                pos += 16;
            }
            if matches!(i.op, fp::TEX | fp::TXP | fp::TXD | fp::TXL | fp::TXB) {
                f.textures |= 1 << (i.tex_unit & 15);
            }
            if (0..3).any(|k| i.src[k].file == fp::FILE_INPUT) && i.input == fp::IN_WPOS {
                f.flags |= 1;
            }
        }
        if i.end {
            break;
        }
    }
    if pos > bytes.len() {
        return Err("the fragment program's last constant slot is past its memory".into());
    }
    f.nbytes = pos as u32;
    Ok(f)
}

fn fragment(bytes: &[u8], control: u32, colors: u32) -> Result<(Vec<u32>, Facts), String> {
    let f = fragment_extent(bytes)?;
    let p = fp::decode(&bytes[..f.nbytes as usize]).map_err(|e| e.to_string())?;
    let o = Options {
        fp_color_h0: control & 0x40 == 0,
        fp_depth: control & 0xe != 0,
        fp_colors: colors.clamp(1, 4),
        ..Options::default()
    };
    let spv = translate_fp(&p, &o).map_err(|e| e.to_string())?;
    Ok((spv, f))
}

/// The ABI version ([`ABI`]).
#[unsafe(no_mangle)]
pub extern "C" fn rlnv40_abi() -> u32 {
    ABI
}

/// Translates one program (see `rlnv40.h`).
///
/// # Safety
///
/// `i` points to a valid `rlnv40_in`: for a vertex program `slots` points
/// to 2048 words, for a fragment program `bytes` to `nbytes` bytes; `out`
/// is writable; `why` is NULL or points to `n` writable bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rlnv40_translate(
    i: *const RlNv40In,
    out: *mut RlNv40Out,
    why: *mut c_char,
    n: usize,
) -> c_int {
    let r = catch_unwind(AssertUnwindSafe(|| -> Result<(Vec<u32>, Facts), String> {
        let i = unsafe { &*i };
        match i.stage {
            0 => {
                if i.slots.is_null() {
                    return Err("no vertex program slots".into());
                }
                let s = unsafe { std::slice::from_raw_parts(i.slots, 4 * VP_SLOTS) };
                vertex(s, i.start)
            }
            1 => {
                if i.bytes.is_null() {
                    return Err("no fragment program bytes".into());
                }
                let b = unsafe { std::slice::from_raw_parts(i.bytes, i.nbytes as usize) };
                fragment(b, i.control, i.colors)
            }
            s => Err(format!("stage {s}")),
        }
    }));
    let msg = match r {
        Ok(Ok((spv, f))) => {
            let b = spv.into_boxed_slice();
            let len = b.len() as u32;
            unsafe {
                *out = RlNv40Out {
                    words: Box::into_raw(b).cast::<u32>(),
                    nwords: len,
                    nbytes: f.nbytes,
                    ninsts: f.ninsts,
                    textures: f.textures,
                    flags: f.flags,
                };
            }
            return 0;
        }
        Ok(Err(e)) => e,
        Err(p) => {
            let m = p
                .downcast_ref::<&str>()
                .map(|s| (*s).to_string())
                .or_else(|| p.downcast_ref::<String>().cloned())
                .unwrap_or_default();
            format!("the translator panicked: {m}")
        }
    };
    unsafe { tell(why, n, &msg) };
    -1
}

/// The key of the fragment program at `bytes` (FNV-1a of its instruction
/// slots, the constant slots left out, so a program whose constants are
/// patched in memory keeps its key) and the bytes it spans. 0, or -1 when
/// it has no end inside `n` bytes.
///
/// # Safety
///
/// `bytes` points to `n` readable bytes; `key` and `span` are writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rlnv40_fp_key(
    bytes: *const u8,
    n: u32,
    key: *mut u64,
    span: *mut u32,
) -> c_int {
    if bytes.is_null() {
        return -1;
    }
    let r = catch_unwind(AssertUnwindSafe(|| {
        let b = unsafe { std::slice::from_raw_parts(bytes, n as usize) };
        fragment_extent(b)
    }));
    match r {
        Ok(Ok(f)) => {
            unsafe {
                *key = f.key;
                *span = f.nbytes;
            }
            0
        }
        _ => -1,
    }
}

/// Frees a module [`rlnv40_translate`] made.
///
/// # Safety
///
/// `words` and `n` are what one call of [`rlnv40_translate`] gave, or NULL.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rlnv40_free(words: *mut u32, n: u32) {
    if words.is_null() {
        return;
    }
    drop(unsafe { Box::from_raw(std::ptr::slice_from_raw_parts_mut(words, n as usize)) });
}
