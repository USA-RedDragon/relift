//! The R700 shader translator behind a C ABI (`include/rlr7.h`), so the
//! Wii U runtime translates the GX2 programs a title binds when it draws.
//! Every call catches a panic and reports it as an error; none unwinds
//! into C.

use std::collections::BTreeMap;
use std::ffi::{c_char, c_int};
use std::panic::{AssertUnwindSafe, catch_unwind};

use relift_gpu_r700::ColorExport;
use relift_gpu_r700::blend;
use relift_gpu_r700::decode::{decode, decode_fetch_shader};
use relift_gpu_r700::translate::{Options, PsInput, Stage, translate};

/// The version of this ABI; `rlr7.h`'s `RLR7_ABI` must equal it.
pub const ABI: u32 = 3;

/// `rlr7_in` of `rlr7.h`.
#[repr(C)]
pub struct RlR7In {
    pub stage: u32,
    pub words: *const u32,
    pub nwords: u32,
    pub fetch: *const u32,
    pub nfetch: u32,
    pub num_gprs: u32,
    pub vtx_semantics: *const u32,
    pub nvtx: u32,
    pub param_semantics: *const u32,
    pub nparams: u32,
    pub ps_input_cntl: *const u32,
    pub ninputs: u32,
    pub set: u32,
    pub locations: *const i16,
    pub cb_color_info: *const u32,
    pub ncolor: u32,
    pub cb_color_control: u32,
    pub raw_exports: u32,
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
    // SAFETY: the caller gives `n` writable bytes at `why`, and k < n.
    unsafe {
        std::ptr::copy_nonoverlapping(b.as_ptr(), why.cast::<u8>(), k);
        *why.add(k) = 0;
    }
}

/// `n` items at `p` (none for NULL).
///
/// # Safety
///
/// `p` is NULL or points to `n` readable items.
unsafe fn slice<'a, T>(p: *const T, n: u32) -> &'a [T] {
    if p.is_null() || n == 0 {
        return &[];
    }
    // SAFETY: as this function's contract.
    unsafe { std::slice::from_raw_parts(p, n as usize) }
}

/// The options and programs `i` describes.
///
/// # Safety
///
/// Every pointer of `i` is NULL or points to its count of items.
unsafe fn options(i: &RlR7In) -> Result<(Options, Vec<u32>), String> {
    // SAFETY: as this function's contract.
    let (words, fetch, vtx, params, inputs, infos) = unsafe {
        (
            slice(i.words, i.nwords).to_vec(),
            slice(i.fetch, i.nfetch).to_vec(),
            slice(i.vtx_semantics, i.nvtx).to_vec(),
            slice(i.param_semantics, i.nparams).to_vec(),
            slice(i.ps_input_cntl, i.ninputs).to_vec(),
            slice(i.cb_color_info, i.ncolor).to_vec(),
        )
    };
    let mut color_exports = BTreeMap::new();
    for (t, &info) in infos.iter().enumerate() {
        // A blended target keeps its float export: the host converts and blends it (see `rlr7_blend`).
        if blend::enabled(i.cb_color_control, info, t as u32) {
            continue;
        }
        let e = ColorExport::of(info, i.cb_color_control, t as u32)
            .map_err(|e| format!("colour export: {e}"))?;
        color_exports.insert(t as u32, e);
    }
    let locations = if i.locations.is_null() {
        None
    } else {
        // SAFETY: a non-NULL table has 256 entries.
        let t = unsafe { slice(i.locations, 256) };
        Some(
            t.iter()
                .enumerate()
                .filter(|&(_, &l)| l >= 0)
                .map(|(s, &l)| (s as u32, l as u32))
                .collect::<BTreeMap<u32, u32>>(),
        )
    };
    let stage = match i.stage {
        0 => Stage::Vertex,
        1 => Stage::Pixel,
        s => return Err(format!("stage {s}")),
    };
    let fetch = if fetch.is_empty() {
        None
    } else {
        Some(decode_fetch_shader(&fetch).map_err(|e| format!("fetch shader: {e}"))?)
    };
    Ok((
        Options {
            stage,
            num_gprs: i.num_gprs,
            clause_temps: 4,
            vtx_semantics: vtx,
            param_semantics: params,
            ps_inputs: inputs.iter().map(|&c| PsInput::of(c)).collect(),
            kat: false,
            fetch,
            set: i.set,
            locations,
            color_exports,
            raw_exports: (i.raw_exports != 0).then_some(i.raw_exports),
        },
        words,
    ))
}

/// The ABI version ([`ABI`]).
#[unsafe(no_mangle)]
pub extern "C" fn rlr7_abi() -> u32 {
    ABI
}

/// Translates one program (see `rlr7.h`).
///
/// # Safety
///
/// `i` points to a valid `rlr7_in` whose pointers are NULL or point to
/// their counts of items; `out` and `nout` are writable; `why` is NULL or
/// points to `n` writable bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rlr7_translate(
    i: *const RlR7In,
    out: *mut *mut u32,
    nout: *mut u32,
    why: *mut c_char,
    n: usize,
) -> c_int {
    let r = catch_unwind(AssertUnwindSafe(|| -> Result<Vec<u32>, String> {
        // SAFETY: as this function's contract.
        let (o, words) = unsafe { options(&*i)? };
        let p = decode(&words).map_err(|e| format!("decode: {e}"))?;
        translate(&p, &o).map_err(|e| e.to_string())
    }));
    let msg = match r {
        Ok(Ok(spv)) => {
            let b = spv.into_boxed_slice();
            let len = b.len() as u32;
            // SAFETY: the caller gives writable `out` and `nout`.
            unsafe {
                *nout = len;
                *out = Box::into_raw(b).cast::<u32>();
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
    // SAFETY: as this function's contract.
    unsafe { tell(why, n, &msg) };
    -1
}

/// Frees a module [`rlr7_translate`] made.
///
/// # Safety
///
/// `words` and `n` are what one call of [`rlr7_translate`] gave, or NULL.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rlr7_free(words: *mut u32, n: u32) {
    if words.is_null() {
        return;
    }
    // SAFETY: the pointer and length came from a boxed slice of n words.
    drop(unsafe { Box::from_raw(std::ptr::slice_from_raw_parts_mut(words, n as usize)) });
}

/// `rlr7_blend` of `rlr7.h`: the host blend state of one target.
#[repr(C)]
pub struct RlR7Blend {
    pub enable: u32,
    pub color_src: u32,
    pub color_dst: u32,
    pub color_op: u32,
    pub alpha_src: u32,
    pub alpha_dst: u32,
    pub alpha_op: u32,
}

/// The host blend state of colour target `target` (see `rlr7.h`).
///
/// # Safety
///
/// `out` is writable; `why` is NULL or points to `n` writable bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rlr7_blend(
    cb_color_control: u32,
    cb_color_info: u32,
    cb_blend_control: u32,
    target: u32,
    out: *mut RlR7Blend,
    why: *mut c_char,
    n: usize,
) -> c_int {
    match blend::of(cb_color_control, cb_color_info, cb_blend_control, target) {
        Ok(b) => {
            let o = match b {
                None => RlR7Blend {
                    enable: 0,
                    color_src: 0,
                    color_dst: 0,
                    color_op: 0,
                    alpha_src: 0,
                    alpha_dst: 0,
                    alpha_op: 0,
                },
                Some(b) => RlR7Blend {
                    enable: 1,
                    color_src: b.color.src as u32,
                    color_dst: b.color.dst as u32,
                    color_op: b.color.op as u32,
                    alpha_src: b.alpha.src as u32,
                    alpha_dst: b.alpha.dst as u32,
                    alpha_op: b.alpha.op as u32,
                },
            };
            // SAFETY: the caller gives a writable `out`.
            unsafe { *out = o };
            0
        }
        Err(e) => {
            // SAFETY: as this function's contract.
            unsafe { tell(why, n, &e) };
            -1
        }
    }
}
