//! Known answers from an RTX 3090: every recorded program is translated for
//! several hosts, validated, and run by a SPIR-V interpreter under each
//! denormal behavior the host may have; every output must match the device
//! bit for bit. See tests/kat/file.rs for the data and kat/README.md for how
//! it was recorded.

mod common;
#[path = "kat/file.rs"]
mod file;
#[path = "kat/maxwell.rs"]
mod maxwell;

use common::translate_with;
use relift_gpu_nv::translate::pseudo::{I2F_IABS, I2F_INEG, MUFU_SAT, RRO_EX2, RRO_SINCOS, XMAD};
use relift_gpu_nv::translate::{
    Denorm as HostDenorm, FIX_ROUND_AFTER, FIX_ZERO_SIGN, GUEST_MEMORY_SET, HostProfile, Math,
    Options, POOL_ARRAY_BINDING, POOL_SET, POOL_TABLE_BINDING, POOL_TABLE_FIRST, POOL_TABLE_STRIDE,
    POOL_TOP_BITS, POOL_TOP_SHIFT, TRACE_BINDING, TRACE_HEADER_WORDS, TRACE_SLOT_WORDS,
    TRACE_STAGE_WORDS, Trace,
};
use relift_gpu_nv::{Inst, Operand, RegMods};
use relift_gpu_spvi::{Denorm, Env, Memory, Module, Run};
use std::collections::{HashMap, HashSet};
use std::sync::OnceLock;

/// Variants the translator rejects, as it should: it cannot do them exactly
/// yet. Their vectors stay for when it learns them.
const REJECTED: &[&str] = &[
    "F2FP.BF16.PACK_AB",
    "F2FP.RELU.BF16.PACK_AB",
    "F2FP.BF16.PACK_AB.RZ",
    "F2FP.RELU.BF16.PACK_AB.RZ",
    "F2FP.SATFINITE.BF16.PACK_AB.RZ",
    "HADD2 bit 85",
    "HMUL2 bit 85",
    "HMUL2.FMZ",
    "HFMA2.FMZ",
    "HFMA2.BF16_V2",
    // Rejected on the hosts without shaderInt64 only (the double precision model).
];

/// How a known mismatch may differ from the device.
#[derive(Clone, Copy, PartialEq, Eq)]
enum Known {
    /// Only where both are NaN: the device writes 0x7fffffff for every NaN
    /// result, the translation keeps a host NaN.
    NanBits,
}

/// Variants that translate but still differ from the device in a way a fix
/// in flight addresses. Every other difference fails, and so does an entry
/// that no longer differs, so each goes away with its fix.
const KNOWN: &[(&str, &[&str], Known)] = &[(
    "half",
    &[
        "HADD2.F32 -RZ, b",
        "HADD2.F32 -RZ, b.H0_H0",
        "HADD2.F32 -RZ, b.H1_H1",
        "HADD2.F32 -RZ, -|b|.H1_H1",
        "HADD2.F32.FTZ -RZ, b.H1_H1",
    ],
    Known::NanBits,
)];

fn known(family: &str, label: &str) -> Option<Known> {
    KNOWN
        .iter()
        .find(|k| k.0 == family && k.1.contains(&label))
        .map(|k| k.2)
}

fn is_nan(x: u32) -> bool {
    x & 0x7fff_ffff > 0x7f80_0000
}

const CBUF: u64 = 0x1_0000_0000;
const IN: u64 = 0x2_0000_0000;
const OUT: u64 = 0x3_0000_0000;
/// Where the compute base table lies (see [`base_bindings`]).
const BASE_TABLE: u64 = 0x4_0000_0000;
/// Where the pool table lies (see [`exec_pools`]).
const POOL_TABLE: u64 = 0x5_0000_0000;
/// Where the trace buffer lies.
const TRACE: u64 = 0x6_0000_0000;

/// The hosts the programs run for: the ones with buffer device addresses
/// (the interpreter has no segment table). NVIDIA uses the MUFU model too:
/// its native path relies on the driver, which an interpreter cannot check.
///
/// Each is translated as for a device that imports guest memory: the
/// interpreter has no push constants, which the written-page marks of a
/// mirroring host read (`tests/mem.rs` checks those).
fn hosts() -> Vec<HostProfile> {
    let mut v: Vec<HostProfile> = ["nvidia", "radv", "lavapipe", "adreno", "moltenvk"]
        .iter()
        .map(|n| unmirrored(n))
        .collect();
    for (f16, nan) in [(false, false), (true, false), (false, true)] {
        let mut h = HostProfile::nvidia();
        h.name = format!("nvidia, native halves {f16}, canonical NaNs {nan}");
        h.native_f16 = f16;
        h.canonical_nan = nan;
        v.push(h);
    }
    v
}

/// Preset `name` without the written-page marks (see [`hosts`]).
fn unmirrored(name: &str) -> HostProfile {
    HostProfile {
        mirror_writes: false,
        ..HostProfile::preset(name).unwrap()
    }
}

/// The denormal behaviors a host may show for a module.
fn behaviors(m: &Module, host: &HostProfile) -> Vec<(Denorm, bool)> {
    if m.modes.contains(&4459) {
        return vec![(Denorm::Preserve, false)];
    }
    if m.modes.contains(&4460) {
        return vec![(Denorm::FlushBefore, false), (Denorm::FlushAfter, false)];
    }
    if let Some(fix) = host.flush_fix {
        let mut v = Vec::new();
        if fix & FIX_ROUND_AFTER != 0 {
            v.push((Denorm::FlushAfter, fix & FIX_ZERO_SIGN != 0));
        }
        if fix & FIX_ROUND_AFTER == 0 {
            v.push((Denorm::FlushBefore, fix & FIX_ZERO_SIGN != 0));
        }
        return v;
    }
    match host.denorm {
        HostDenorm::Flush => vec![(Denorm::FlushBefore, false)],
        HostDenorm::Preserve => vec![(Denorm::Preserve, false)],
        HostDenorm::Unknown => vec![
            (Denorm::Preserve, false),
            (Denorm::FlushBefore, false),
            (Denorm::FlushAfter, false),
        ],
    }
}

fn spirv_bytes(w: &[u32]) -> Vec<u8> {
    w.iter().flat_map(|x| x.to_le_bytes()).collect()
}

/// Runs one program on one row: the wrapper reads the row from `c[0][0x160]`
/// and writes its outputs to `c[0][0x168]`, both for thread 0.
fn exec(
    m: &Module,
    behavior: (Denorm, bool),
    canonical_nan: bool,
    row: &[u32; 4],
    outs: usize,
) -> Vec<u32> {
    exec_pools(m, behavior, canonical_nan, row, outs, Some(IN), 0).0
}

/// [`exec`] with a trace buffer (see `Options::trace`) of `trace_words`
/// at [`TRACE`], whose bytes come back with the outputs.
fn exec_traced(
    m: &Module,
    behavior: (Denorm, bool),
    canonical_nan: bool,
    row: &[u32; 4],
    outs: usize,
    trace_words: u32,
) -> (Vec<u32>, Vec<u8>) {
    exec_pools(m, behavior, canonical_nan, row, outs, Some(IN), trace_words)
}

/// The pool table the runtime writes (nvn_pool_table_words) for `pieces`
/// (start, size; sorted by start): the count, the pieces, and the index's
/// top level, one word per `1 << POOL_TOP_SHIFT` bytes holding the pieces
/// starting at or below its unit's first byte (no lower levels: the
/// lookup counts on through the pieces in the unit), each piece's
/// descriptor slot its own place.
fn pool_table_bytes(pieces: &[(u64, u32)]) -> Vec<u8> {
    let first = POOL_TABLE_FIRST + POOL_TABLE_STRIDE * pieces.len() as u32;
    let top = 1u32 << POOL_TOP_BITS;
    let pages = first + relift_gpu_nv::translate::POOL_INDEX_WORDS + top;
    let mut w = vec![0u32; (pages + relift_gpu_nv::translate::POOL_ENTRY_WORDS) as usize];
    w[(pages - top) as usize..pages as usize].fill(relift_gpu_nv::translate::POOL_PAGE_DIR_MISS);
    w[0] = pieces.len() as u32;
    w[1] = top;
    w[2] = first;
    w[3] = pieces.len() as u32;
    for (k, &(at, size)) in pieces.iter().enumerate() {
        let e = (POOL_TABLE_FIRST + POOL_TABLE_STRIDE * k as u32) as usize;
        w[e] = at as u32;
        w[e + 1] = (at >> 32) as u32;
        w[e + 2] = size;
        w[e + 3] = k as u32;
    }
    for t in 0..top {
        let start = u64::from(t) << POOL_TOP_SHIFT;
        w[(first + t) as usize] = pieces.iter().filter(|p| p.0 <= start).count() as u32;
    }
    w.iter().flat_map(|x| x.to_le_bytes()).collect()
}

fn exec_pools(
    m: &Module,
    behavior: (Denorm, bool),
    canonical_nan: bool,
    row: &[u32; 4],
    outs: usize,
    input_pool: Option<u64>,
    trace_words: u32,
) -> (Vec<u32>, Vec<u8>) {
    let mut cb = vec![0u8; 0x10000];
    for k in 0..3 {
        cb[4 * k..4 * k + 4].copy_from_slice(&1u32.to_le_bytes());
    }
    cb[0x160..0x168].copy_from_slice(&IN.to_le_bytes());
    cb[0x168..0x170].copy_from_slice(&OUT.to_le_bytes());
    let input: Vec<u8> = row.iter().flat_map(|x| x.to_le_bytes()).collect();
    let (mut uniforms, table) = base_bindings(&cb);
    uniforms.insert(relift_gpu_nv::translate::cbuf_binding(1), IN);
    let pools = input_pool.is_some();
    let pieces: &[(u64, u32)] = if pools { &[(IN, 16), (OUT, 64)] } else { &[] };
    let mut arrays = HashMap::new();
    for (k, &(at, _)) in pieces.iter().enumerate() {
        arrays.insert(
            (POOL_SET, POOL_ARRAY_BINDING, k as u64),
            if at == IN { input_pool.unwrap() } else { at },
        );
    }
    // The table holds the whole index and page table (over a MiB): made once per layout, not per row.
    static WITH_POOLS: OnceLock<Vec<u8>> = OnceLock::new();
    static WITHOUT: OnceLock<Vec<u8>> = OnceLock::new();
    let pool_table = if pools { &WITH_POOLS } else { &WITHOUT }
        .get_or_init(|| pool_table_bytes(pieces))
        .clone();
    uniforms.insert((POOL_SET, POOL_TABLE_BINDING), POOL_TABLE);
    uniforms.insert((GUEST_MEMORY_SET, TRACE_BINDING), TRACE);
    let mem = Memory {
        regions: vec![
            (CBUF, cb),
            (IN, input),
            (OUT, vec![0; 64]),
            (BASE_TABLE, table),
            (POOL_TABLE, pool_table),
            (TRACE, vec![0; 4 * trace_words as usize]),
        ],
    };
    let env = Env {
        denorm: behavior.0,
        canonical_nan,
        mul_zero_positive: behavior.1,
        uniforms,
        arrays,
        local_id: [0; 3],
        group_id: [0; 3],
        local_index: 0,
        subgroup_size: 32,
        fold_identity: true,
        io: Default::default(),
        images: HashMap::new(),
        log_stores: false,
    };
    let mut old = relift_gpu_spvi::reference::Run::new(m, &env, mem.clone());
    old.main();
    let mut r = Run::new(m, &env, mem);
    r.main();
    assert_eq!(
        r.mem.regions, old.mem.regions,
        "compiled and reference memory"
    );
    assert_eq!(r.steps, old.steps, "compiled and reference steps");
    let out = (0..outs)
        .map(|k| r.mem.read(OUT + 4 * k as u64, 4) as u32)
        .collect();
    let trace = r
        .mem
        .regions
        .iter()
        .find(|(b, _)| *b == TRACE)
        .map(|(_, t)| t.clone())
        .unwrap_or_default();
    (out, trace)
}

/// The buffers a compute program reaches, as the runtime binds them:
/// c[0] at (1, 0), and for each address in c[0] a storage buffer from that
/// address at the base's binding, with the base table (where each starts)
/// at `BASE_TABLE`. The programs then read and write the same bytes as
/// through the addresses.
fn base_bindings(cb: &[u8]) -> (HashMap<(u32, u32), u64>, Vec<u8>) {
    use relift_gpu_nv::translate::{
        COMPUTE_BASE_BYTES, COMPUTE_BASE_TABLE_BINDING, compute_base_binding,
    };
    let mut u = HashMap::from([
        ((1, 0), CBUF),
        ((1, COMPUTE_BASE_TABLE_BINDING), BASE_TABLE),
    ]);
    let mut table = vec![0u8; 0x10000];
    for off in (0x10..COMPUTE_BASE_BYTES).step_by(8) {
        let o = off as usize;
        let addr = u64::from_le_bytes(cb[o..o + 8].try_into().unwrap());
        if addr != 0 {
            u.insert((1, compute_base_binding(off)), addr);
            let w = o / 8 * 4;
            table[w..w + 4].copy_from_slice(&(addr as u32).to_le_bytes());
        }
    }
    (u, table)
}

fn check_family(name: &str) {
    let f = file::load(name);
    let mut failures = Vec::new();
    for v in &f.variants {
        let p = relift_gpu_sm86::program::parse(&v.code);
        let mut seen = HashSet::new();
        let mut rejected = None;
        let known = known(name, &v.label);
        let mut any_known = false;
        for host in hosts() {
            let o = Options {
                host: host.clone(),
                exact_mufu: true,
                ..Options::default()
            };
            let s = match translate_with(&p, &o) {
                Ok(s) => s,
                Err(e) => {
                    rejected = Some(e.to_string());
                    continue;
                }
            };
            let m = Module::parse(&s.spirv);
            for d in behaviors(&m, &host) {
                if !seen.insert((spirv_bytes(&s.spirv), d)) {
                    continue;
                }
                let mut bad = 0;
                for (i, row) in f.rows.iter().enumerate() {
                    let got = exec(&m, d, host.canonical_nan, row, v.outs);
                    let want = &v.expect[i * v.outs..(i + 1) * v.outs];
                    if got == want {
                        continue;
                    }
                    let nan_only = got
                        .iter()
                        .zip(want)
                        .all(|(g, w)| g == w || is_nan(*g) && is_nan(*w));
                    if known == Some(Known::NanBits) && nan_only {
                        any_known = true;
                        continue;
                    }
                    bad += 1;
                    if bad <= 3 {
                        failures.push(format!(
                            "{name}: {} on {} ({d:?}): in {:08x?} device {:08x?} translated {:08x?}",
                            v.label,
                            host.name,
                            &row[..f.nin],
                            want,
                            got
                        ));
                    }
                }
                if bad > 3 {
                    failures.push(format!(
                        "{name}: {} on {} ({d:?}): {bad} of {} rows differ",
                        v.label,
                        host.name,
                        f.rows.len()
                    ));
                }
            }
        }
        if known.is_some() && !any_known && rejected.is_none() {
            failures.push(format!(
                "{name}: {} now matches: drop it from KNOWN",
                v.label
            ));
        }
        match (rejected, REJECTED.contains(&v.label.as_str())) {
            (Some(e), false) => failures.push(format!("{name}: {} rejected: {e}", v.label)),
            (None, true) => failures.push(format!(
                "{name}: {} now translates: drop it from REJECTED",
                v.label
            )),
            _ => {}
        }
    }
    assert!(
        failures.is_empty(),
        "{} failures:\n{}",
        failures.len(),
        failures.join("\n")
    );
}

/// Maxwell's `MUFU` with `.SAT`, a pseudo-instruction in place of the
/// `MUFU` word of each recorded single-precision variant: every output
/// must be the device's result clamped to [0, 1] with NaN and the negative
/// sign to +0, the saturation of every float result.
#[test]
fn maxwell_mufu_sat_clamps_the_device_result() {
    let sat = |x: u32| {
        if is_nan(x) || x & 0x8000_0000 != 0 {
            0
        } else if x >= 0x3f80_0000 {
            0x3f80_0000
        } else {
            x
        }
    };
    let host = HostProfile::preset("lavapipe").unwrap();
    let o = Options {
        host: host.clone(),
        exact_mufu: true,
        ..Options::default()
    };
    let mut checked = 0;
    for name in [
        "mufu_rcp",
        "mufu_rsq",
        "mufu_sqrt",
        "mufu_ex2",
        "mufu_lg2",
        "mufu_sin",
        "mufu_cos",
    ] {
        let f = file::load(name);
        for v in f.variants.iter().filter(|v| !v.label.contains("F16")) {
            let mut p = relift_gpu_sm86::program::parse(&v.code);
            let decoded = p.code.clone();
            let Some(k) = decoded
                .iter()
                .position(|d| d.as_ref().is_ok_and(|i| i.mnemonic == "MUFU"))
            else {
                continue;
            };
            let mut i = decoded[k].clone().unwrap();
            i.mods.push(MUFU_SAT);
            p.code[k] = Ok(i);
            let s = translate_with(&p, &o).unwrap_or_else(|e| panic!("{name} {}: {e}", v.label));
            let m = Module::parse(&s.spirv);
            for d in behaviors(&m, &host) {
                for (r, row) in f.rows.iter().enumerate() {
                    let got = exec(&m, d, host.canonical_nan, row, v.outs);
                    let want: Vec<u32> = v.expect[r * v.outs..(r + 1) * v.outs]
                        .iter()
                        .map(|x| sat(*x))
                        .collect();
                    assert_eq!(got, want, "{name} {} row {row:08x?}", v.label);
                }
            }
            checked += 1;
        }
    }
    assert!(checked >= 7, "{checked} variants");
}

/// Maxwell's `RRO.SINCOS` and `RRO.EX2`, pseudo-instructions in place of
/// the `MUFU` word of the recorded `MUFU.SIN` and `MUFU.EX2` programs, on
/// their input rows: `.SINCOS` gives the operand in turns (times
/// `1 / (2 pi)`, rounded toward zero, denormals kept) and `.EX2` the
/// operand itself, with the operand's negation and absolute value.
#[test]
fn maxwell_rro_gives_the_mufu_operand() {
    let rz = |x: u32| {
        let p = f64::from(f32::from_bits(x)) * f64::from(f32::from_bits(0x3e22_f983));
        let mut r = p as f32;
        if f64::from(r).abs() > p.abs() {
            r = f32::from_bits(r.to_bits() - 1);
        }
        r.to_bits()
    };
    let host = HostProfile::preset("lavapipe").unwrap();
    let o = Options {
        host: host.clone(),
        ..Options::default()
    };
    for (name, kind) in [("mufu_sin", RRO_SINCOS), ("mufu_ex2", RRO_EX2)] {
        let f = file::load(name);
        let v = f
            .variants
            .iter()
            .find(|v| !v.label.contains("F16"))
            .expect("a variant");
        let mut p = relift_gpu_sm86::program::parse(&v.code);
        let decoded = p.code.clone();
        let k = decoded
            .iter()
            .position(|d| d.as_ref().is_ok_and(|i| i.mnemonic == "MUFU"))
            .expect("a MUFU");
        let mufu = decoded[k].clone().unwrap();
        let src = match &mufu.ops[1] {
            Operand::Reg(n, _) => *n,
            o => panic!("MUFU operand {o}"),
        };
        for (neg, abs) in [(false, false), (true, false), (false, true)] {
            let mut i = Inst::new("RRO");
            i.mods.push(kind);
            i.ops.push(mufu.ops[0].clone());
            i.ops.push(Operand::Reg(
                src,
                RegMods {
                    neg,
                    abs,
                    ..RegMods::default()
                },
            ));
            p.code[k] = Ok(i);
            let s = translate_with(&p, &o).unwrap_or_else(|e| panic!("{name}: {e}"));
            let m = Module::parse(&s.spirv);
            let mut n = 0;
            for row in f.rows.iter().filter(|r| !is_nan(r[0])) {
                let mut x = row[0];
                if abs {
                    x &= 0x7fff_ffff;
                }
                if neg {
                    x ^= 0x8000_0000;
                }
                let want = if kind == RRO_SINCOS { rz(x) } else { x };
                let got = exec(
                    &m,
                    (Denorm::Preserve, false),
                    host.canonical_nan,
                    row,
                    v.outs,
                );
                assert_eq!(
                    got[0], want,
                    "{name} {kind} -{neg} |{abs}| in {:08x}",
                    row[0]
                );
                n += 1;
            }
            assert!(n > 100, "{name}: {n} rows");
        }
    }
}

/// Maxwell's `I2F` with an integer `.ABS` or `.NEG`, pseudo-instructions in
/// place of the `I2F` word of the recorded 32-bit round-to-nearest
/// variants: the device's results equal Rust's conversion on every row, and
/// the pseudo-instruction's results equal that conversion of the source's
/// wrapping absolute value, then its wrapping negation.
#[test]
fn maxwell_i2f_converts_the_integer_abs_and_neg() {
    let host = HostProfile::preset("lavapipe").unwrap();
    let o = Options {
        host: host.clone(),
        ..Options::default()
    };
    let f = file::load("i2f");
    let mut checked = 0;
    for label in ["I2F.F32.S32.RN", "I2F.F32.U32.RN"] {
        let signed = label.contains("S32");
        let cvt = |x: u32| {
            if signed {
                (x as i32 as f32).to_bits()
            } else {
                (x as f32).to_bits()
            }
        };
        let v = f
            .variants
            .iter()
            .find(|v| v.label == label)
            .unwrap_or_else(|| panic!("{label} recorded"));
        for (r, row) in f.rows.iter().enumerate() {
            assert_eq!(
                v.expect[r * v.outs],
                cvt(row[0]),
                "{label} device {:08x}",
                row[0]
            );
        }
        let mut p = relift_gpu_sm86::program::parse(&v.code);
        let decoded = p.code.clone();
        let k = decoded
            .iter()
            .position(|d| d.as_ref().is_ok_and(|i| i.mnemonic == "I2F"))
            .expect("an I2F");
        let plain = decoded[k].clone().unwrap();
        for (abs, neg) in [(true, false), (false, true), (true, true)] {
            let mut i = plain.clone();
            if abs {
                i.mods.push(I2F_IABS);
            }
            if neg {
                i.mods.push(I2F_INEG);
            }
            p.code[k] = Ok(i);
            let s = translate_with(&p, &o).unwrap_or_else(|e| panic!("{label}: {e}"));
            let m = Module::parse(&s.spirv);
            for row in &f.rows {
                let mut x = row[0];
                if abs {
                    x = (x as i32).wrapping_abs() as u32;
                }
                if neg {
                    x = x.wrapping_neg();
                }
                let got = exec(
                    &m,
                    (Denorm::Preserve, false),
                    host.canonical_nan,
                    row,
                    v.outs,
                );
                assert_eq!(got[0], cvt(x), "{label} |{abs}| -{neg} in {:08x}", row[0]);
            }
            checked += 1;
        }
    }
    assert_eq!(checked, 6);
}

/// Maxwell's `XMAD` as Ryujinx's `EmitXmad` computes it, on 32-bit words.
fn xmad_ref(a: u32, b: u32, c: u32, m: &[&str]) -> u32 {
    let has = |x: &str| m.contains(&x);
    let ext = |v: u32, high: bool, signed: bool| match (high, signed) {
        (true, true) => ((v as i32) >> 16) as u32,
        (true, false) => v >> 16,
        (false, true) => i32::from(v as u16 as i16) as u32,
        (false, false) => v & 0xffff,
    };
    let ea = ext(a, has("H1A"), has("ASIGNED"));
    let eb = ext(b, has("H1B"), has("BSIGNED"));
    let mut p = ea.wrapping_mul(eb);
    if has("PSL") {
        p <<= 16;
    }
    let c = if has("CLO") {
        c & 0xffff
    } else if has("CHI") {
        c >> 16
    } else if has("CBCC") {
        c.wrapping_add(b << 16)
    } else if has("CSFU") {
        c.wrapping_sub(((ea >> 31) << 16).wrapping_add((eb >> 31) << 16))
    } else {
        c
    };
    let r = p.wrapping_add(c);
    if has("MRG") {
        (r & 0xffff) | (b << 16)
    } else {
        r
    }
}

/// Maxwell's `XMAD`, the translator's pseudo-instruction in place of the
/// recorded `IMAD.U32 R12, R4, R5, R6`: on every row and each mode, half,
/// sign, shift and merge, the module's result equals Ryujinx's `EmitXmad`
/// computed in Rust.
#[test]
fn maxwell_xmad_follows_its_halves_and_modes() {
    let host = HostProfile::preset("lavapipe").unwrap();
    let o = Options {
        host: host.clone(),
        ..Options::default()
    };
    let f = file::load("int");
    let v = f
        .variants
        .iter()
        .find(|v| v.label == "IMAD")
        .expect("IMAD recorded");
    let mut p = relift_gpu_sm86::program::parse(&v.code);
    let decoded = p.code.clone();
    let k = decoded
        .iter()
        .position(|d| {
            d.as_ref().is_ok_and(|i| {
                i.mnemonic == "IMAD" && i.ops.first() == Some(&Operand::Reg(12, RegMods::default()))
            })
        })
        .expect("an IMAD");
    let imad = decoded[k].clone().unwrap();
    let cases: &[&[&str]] = &[
        &[],
        &["H1A", "H1B"],
        &["ASIGNED", "BSIGNED"],
        &["ASIGNED", "H1A", "BSIGNED"],
        &["PSL", "CLO"],
        &["CHI", "H1B"],
        &["CBCC"],
        &["CSFU", "ASIGNED", "BSIGNED", "H1A"],
        &["MRG", "PSL", "H1B"],
    ];
    for m in cases {
        let mut i = Inst::new(XMAD);
        i.mods.extend(m.iter().copied());
        i.ops = imad.ops[..4].to_vec();
        p.code[k] = Ok(i);
        let s = translate_with(&p, &o).unwrap_or_else(|e| panic!("{m:?}: {e}"));
        let module = Module::parse(&s.spirv);
        for row in &f.rows {
            let got = exec(
                &module,
                (Denorm::Preserve, false),
                host.canonical_nan,
                row,
                v.outs,
            );
            let want = xmad_ref(row[0], row[1], row[2], m);
            assert_eq!(got[0], want, "XMAD {m:?} on {row:08x?}");
        }
    }
}

macro_rules! families {
    ($($n:ident),*) => {
        $(#[test] fn $n() { check_family(stringify!($n)); })*

        #[test]
        fn every_file_has_a_test() {
            let listed: Vec<&str> = vec![$(stringify!($n)),*];
            for n in file::names() {
                assert!(listed.contains(&n.as_str()), "tests/kat/{n}.kat has no test");
            }
        }
    };
}

families!(
    shf, fadd, fmul, ffma, fcmp, f2i, f2i_f16, i2f, f2f, frnd, f2fp, half, int, mufu_f16, mufu_64h,
    mufu_rcp, mufu_rsq, mufu_sqrt, mufu_ex2, mufu_lg2, mufu_sin, mufu_cos, ftz_chain
);

/// The families whose results native math should keep close to the
/// device's: the float arithmetic and the single-precision MUFU functions.
const NATIVE_CLOSE: &[&str] = &[
    "fadd",
    "fmul",
    "ffma",
    "mufu_rcp",
    "mufu_rsq",
    "mufu_sqrt",
    "mufu_ex2",
    "mufu_lg2",
    "mufu_sin",
    "mufu_cos",
];

/// `got` is within `2^-10` of `want`, relative above one and absolute
/// below, or both are NaN, or `want` is not finite.
fn native_close(got: u32, want: u32) -> bool {
    let (g, w) = (f32::from_bits(got), f32::from_bits(want));
    if !w.is_finite() || got == want || g.is_nan() && w.is_nan() {
        return true;
    }
    (g - w).abs() <= w.abs().max(1.0) / 1024.0
}

/// An ordinary input for comparing native math with the device: a normal
/// float between `2^-20` and `2^10` in magnitude, and positive for the
/// functions defined only there. Elsewhere the host's own math may differ
/// as much as it likes (denormals, huge angles, NaN from a negative root).
fn ordinary(x: u32, family: &str) -> bool {
    let e = (x >> 23 & 0xff) as i32 - 127;
    let positive = x & 0x8000_0000 == 0 || !matches!(family, "mufu_rsq" | "mufu_sqrt" | "mufu_lg2");
    (-20..=10).contains(&e) && positive
}

/// Native math ([`Math::Native`]) translates and validates every recorded
/// program on every host (but the variants exact math rejects), and on the
/// interpreter its float and MUFU results stay close to the device's for
/// nearly every row: a wrong operation or a sine off by its scale fails.
#[test]
fn native_math_translates_every_family() {
    let mut failures = Vec::new();
    for name in file::names() {
        let f = file::load(&name);
        for v in &f.variants {
            let p = relift_gpu_sm86::program::parse(&v.code);
            for host in hosts() {
                let o = Options {
                    host: host.clone(),
                    math: Math::Native,
                    ..Options::default()
                };
                let s = match translate_with(&p, &o) {
                    Ok(s) => s,
                    Err(e) => {
                        if !REJECTED.contains(&v.label.as_str()) {
                            failures.push(format!(
                                "{name}: {} on {} rejected: {e}",
                                v.label, host.name
                            ));
                        }
                        continue;
                    }
                };
                if !NATIVE_CLOSE.contains(&name.as_str()) || v.label.contains(".R") {
                    continue;
                }
                let m = Module::parse(&s.spirv);
                let d = behaviors(&m, &host)[0];
                let far = f
                    .rows
                    .iter()
                    .enumerate()
                    .filter(|(_, row)| row[..f.nin].iter().all(|&x| ordinary(x, &name)))
                    .filter(|(i, row)| {
                        let got = exec(&m, d, host.canonical_nan, row, v.outs);
                        let want = &v.expect[i * v.outs..(i + 1) * v.outs];
                        !got.iter().zip(want).all(|(g, w)| native_close(*g, *w))
                    })
                    .count();
                if far * 50 > f.rows.len() {
                    failures.push(format!(
                        "{name}: {} on {}: {far} of {} rows far from the device",
                        v.label,
                        host.name,
                        f.rows.len()
                    ));
                }
            }
        }
    }
    assert!(
        failures.is_empty(),
        "{} failures:\n{}",
        failures.len(),
        failures.join("\n")
    );
}

/// A pseudo-random 32-bit sequence (xorshift32).
fn xorshift(x: &mut u32) -> u32 {
    *x ^= *x << 13;
    *x ^= *x >> 17;
    *x ^= *x << 5;
    *x
}

/// Operand pairs at the edge of the normal range: random bits, denormals and
/// the smallest normals, and pairs whose product lands just below the
/// smallest normal number (a quarter with the mantissas that put it in the
/// window where rounding before and after the flush differ).
fn edge_rows(n: usize) -> Vec<[u32; 4]> {
    let mut x = 0x2545_f491;
    let mut rows = vec![
        [0x00ff_ffff, 0x3f00_0000, 0, 0],
        [0x3f00_0000, 0x00ff_ffff, 0, 0],
        [0x0000_0000, 0xbf80_0000, 0, 0],
        [0x8000_0000, 0x3f80_0000, 0, 0],
        [0x0000_0001, 0xbf80_0000, 0, 0],
        [0x0080_0000, 0xbf00_0000, 0, 0],
    ];
    for _ in 0..n {
        let (kind, r1, r2, r3) = (
            xorshift(&mut x) % 4,
            xorshift(&mut x),
            xorshift(&mut x),
            xorshift(&mut x),
        );
        let (mut a, mut b) = (r1, r2);
        if kind == 1 {
            a = (a & 0x807f_ffff) | (r3 % 4) << 23;
            b = (b & 0x807f_ffff) | ((r3 >> 4) % 4) << 23;
        } else if kind >= 2 {
            let ea = 1 + r3 % 127;
            let eb = (128 - ea as i32 + (r3 >> 8) as i32 % 5 - 2).max(0) as u32;
            a = (a & 0x807f_ffff) | ea << 23;
            b = (b & 0x807f_ffff) | eb << 23;
            if kind == 3 {
                a |= 0x007f_ffff;
                b &= 0xff80_0000;
            }
            if r3 >> 12 & 1 != 0 {
                std::mem::swap(&mut a, &mut b);
            }
        }
        rows.push([a, b, 0, 0]);
    }
    rows
}

/// A host whose probe found only corrections of the flushing model gets the
/// results SM86 gives, on the device it is: the translation for the NVIDIA
/// preset (which flushes as SM86 does) is the reference, and the corrected
/// translation, run on a device with that host's deviation, must equal it
/// on every `.FTZ` multiplication and addition row, edge and random.
#[test]
fn probed_multiplication_fixes_give_the_flushing_results() {
    let rows = edge_rows(20_000);
    for (name, family) in [("fmul", "FMUL.FTZ.RN"), ("fadd", "FADD.FTZ.RN")] {
        let f = file::load(name);
        let v = f.variants.iter().find(|v| v.label == family).unwrap();
        let p = relift_gpu_sm86::program::parse(&v.code);
        let reference = {
            let o = Options {
                host: HostProfile::nvidia(),
                exact_mufu: true,
                ..Options::default()
            };
            let s = translate_with(&p, &o).unwrap();
            let m = Module::parse(&s.spirv);
            rows.iter()
                .map(|r| exec(&m, (Denorm::FlushBefore, false), true, r, v.outs))
                .collect::<Vec<_>>()
        };
        for host in ["adreno", "moltenvk"] {
            let h = unmirrored(host);
            let o = Options {
                host: h.clone(),
                exact_mufu: true,
                ..Options::default()
            };
            let s = translate_with(&p, &o).unwrap();
            let m = Module::parse(&s.spirv);
            let behavior = behaviors(&m, &h);
            assert_eq!(behavior.len(), 1, "{host}");
            let mut bad = 0;
            for (r, want) in rows.iter().zip(&reference) {
                let got = exec(&m, behavior[0], h.canonical_nan, r, v.outs);
                let same = got
                    .iter()
                    .zip(want)
                    .all(|(g, w)| g == w || is_nan(*g) && is_nan(*w));
                if !same {
                    bad += 1;
                    assert!(bad < 4, "{name} {host}: more than 3 rows differ");
                    eprintln!("{name} {host}: in {r:08x?} want {want:08x?} got {got:08x?}");
                }
            }
            assert_eq!(bad, 0, "{name} {host}");
        }
    }
}

/// Trace mode (`Options::trace`) changes no result: every recorded program
/// gives the same outputs with every check on as without it, on every
/// fifth row (the rows are mixed edge and random values; all of them take
/// minutes in the interpreter).
#[test]
fn trace_mode_keeps_every_output() {
    let spec = Trace::parse("nan,inf,denorm").unwrap();
    let mut failures = Vec::new();
    let mut checked = 0;
    for name in file::names() {
        let f = file::load(&name);
        for v in &f.variants {
            let p = relift_gpu_sm86::program::parse(&v.code);
            for host in [unmirrored("nvidia")] {
                let o = Options {
                    host: host.clone(),
                    exact_mufu: true,
                    ..Options::default()
                };
                let Ok(plain) = translate_with(&p, &o) else {
                    continue;
                };
                let traced = translate_with(
                    &p,
                    &Options {
                        trace: Some(spec.clone()),
                        ..o
                    },
                )
                .unwrap_or_else(|e| panic!("{name}: {} traced: {e}", v.label));
                let (mp, mt) = (Module::parse(&plain.spirv), Module::parse(&traced.spirv));
                let d = behaviors(&mp, &host)[0];
                for row in f.rows.iter().step_by(5) {
                    let a = exec(&mp, d, host.canonical_nan, row, v.outs);
                    let words = traced.interface.trace_words;
                    let (b, _) = exec_traced(&mt, d, host.canonical_nan, row, v.outs, words);
                    checked += 1;
                    if a != b && failures.len() < 10 {
                        failures.push(format!(
                            "{name}: {} on {}: in {:08x?} plain {a:08x?} traced {b:08x?}",
                            v.label, host.name, row
                        ));
                    }
                }
            }
        }
    }
    assert!(checked > 2_000, "{checked} rows");
    assert!(failures.is_empty(), "{}", failures.join("\n"));
}

/// An invocation that meets no condition leaves the trace buffer as it was: no sequence number taken, no record
/// written to the trash slot. On the device every miss used to take a device-scope atomic on one shared word and
/// store a record, which made a long fragment program run long enough for the host to lose the device.
#[test]
fn trace_misses_leave_the_buffer_alone() {
    let spec = Trace::parse("nan").unwrap();
    let host = unmirrored("nvidia");
    let f = file::load("fadd");
    let v = &f.variants[0];
    let p = relift_gpu_sm86::program::parse(&v.code);
    let o = Options {
        host: host.clone(),
        exact_mufu: true,
        trace: Some(spec),
        ..Options::default()
    };
    let traced = translate_with(&p, &o).unwrap();
    let m = Module::parse(&traced.spirv);
    let d = behaviors(&m, &host)[0];
    let words = traced.interface.trace_words;
    let finite = f
        .rows
        .iter()
        .find(|r| r.iter().all(|&x| x & 0x7f80_0000 != 0x7f80_0000))
        .expect("a row of finite inputs");
    let (_, t) = exec_traced(&m, d, host.canonical_nan, finite, v.outs, words);
    assert!(t.iter().all(|&b| b == 0), "a miss wrote the trace buffer");
}

/// One slot of a trace buffer (see `Options::trace`): hits, sequence
/// number, PC, destination, value, invocation id and source pairs.
fn slot(t: &[u8], k: usize) -> Vec<u32> {
    let w = |i: usize| u32::from_le_bytes(t[4 * i..4 * i + 4].try_into().unwrap());
    let base =
        (5 * TRACE_STAGE_WORDS + TRACE_HEADER_WORDS) as usize + TRACE_SLOT_WORDS as usize * k;
    (0..TRACE_SLOT_WORDS as usize)
        .map(|i| w(base + i))
        .collect()
}

/// The tracer names the instruction that makes a planted NaN (FADD of
/// opposite infinities), infinity (MUFU.RCP of zero) and minus infinity
/// (MUFU.LG2 of zero), with the value and the operand that made it.
#[test]
fn trace_names_planted_producers() {
    let inf = |x: u32| x & 0x7fff_ffff == 0x7f80_0000;
    type Case = (&'static str, &'static str, &'static str, fn(u32) -> bool);
    let cases: [Case; 3] = [
        ("fadd", "FADD", "nan", is_nan),
        ("mufu_rcp", "MUFU", "inf", inf),
        ("mufu_lg2", "MUFU", "inf", inf),
    ];
    let host = unmirrored("nvidia");
    for (family, mnemonic, cond, made) in cases {
        let f = file::load(family);
        let spec = Trace::parse(cond).unwrap();
        let mut named = 0;
        for v in f.variants.iter().filter(|v| !v.label.contains("F16")) {
            let p = relift_gpu_sm86::program::parse(&v.code);
            let Some(k) = p
                .code
                .iter()
                .position(|d| d.as_ref().is_ok_and(|i| i.mnemonic == mnemonic))
            else {
                continue;
            };
            let o = Options {
                host: host.clone(),
                exact_mufu: true,
                trace: Some(spec.clone()),
                ..Options::default()
            };
            let Ok(s) = translate_with(&p, &o) else {
                continue;
            };
            let m = Module::parse(&s.spirv);
            let d = behaviors(&m, &host)[0];
            for (i, row) in f.rows.iter().enumerate() {
                let want = v.expect[i * v.outs];
                if !made(want) || row[..f.nin].iter().any(|&x| made(x) || is_nan(x)) {
                    continue;
                }
                let words = s.interface.trace_words;
                let (_, t) = exec_traced(&m, d, host.canonical_nan, row, v.outs, words);
                let r = slot(&t, k);
                assert!(
                    r[0] >= 1,
                    "{family} {}: {row:08x?} not caught at {:#x}",
                    v.label,
                    16 * k
                );
                assert_eq!(r[2], 16 * k as u32, "{family} {}: pc", v.label);
                assert!(made(r[4]), "{family} {}: value {:#x}", v.label, r[4]);
                let srcs: Vec<u32> = (0..4).map(|n| r[9 + 2 * n]).collect();
                assert!(
                    row[..f.nin].iter().any(|x| srcs.contains(x)),
                    "{family} {}: sources {:08x?} of {row:08x?}",
                    v.label,
                    srcs
                );
                named += 1;
            }
        }
        assert!(named > 0, "{family}: no planted case");
    }
}

/// Debug info (`Options::debug_info`) and trace mode give modules `spirv-val`
/// accepts for every recorded program, and debug info changes no output.
#[test]
fn debug_info_validates_and_keeps_outputs() {
    let host = unmirrored("nvidia");
    let mut checked = 0;
    for name in file::names() {
        let f = file::load(&name);
        for v in f.variants.iter().step_by(7) {
            let p = relift_gpu_sm86::program::parse(&v.code);
            let o = Options {
                host: host.clone(),
                exact_mufu: true,
                ..Options::default()
            };
            let Ok(plain) = translate_with(&p, &o) else {
                continue;
            };
            let dbg = Options {
                debug_info: true,
                trace: Some(Trace::parse("nan,inf").unwrap()),
                ..o
            };
            let s = common::translate_with(&p, &dbg)
                .unwrap_or_else(|e| panic!("{name}: {} with debug info: {e}", v.label));
            let (mp, md) = (Module::parse(&plain.spirv), Module::parse(&s.spirv));
            let d = behaviors(&mp, &host)[0];
            let row = &f.rows[0];
            let a = exec(&mp, d, host.canonical_nan, row, v.outs);
            let (b, _) = exec_traced(
                &md,
                d,
                host.canonical_nan,
                row,
                v.outs,
                s.interface.trace_words,
            );
            assert_eq!(a, b, "{name}: {}", v.label);
            checked += 1;
        }
    }
    assert!(checked > 50, "{checked} programs");
}

/// A hand-built SASS instruction: opcode, form and fields `(low bit,
/// length, value)` over a word with no predicate guard and no barriers.
fn sass(op: u32, form: u32, fields: &[(u32, u32, u64)]) -> [u8; 16] {
    let mut w: u128 =
        u128::from(op) | (u128::from(form) << 9) | (7u128 << 12) | (7u128 << 110) | (7u128 << 113);
    for &(lo, len, v) in fields {
        let m = ((1u128 << len) - 1) << lo;
        w = (w & !m) | ((u128::from(v) << lo) & m);
    }
    w.to_le_bytes()
}

/// A compute program that loads a word from the 64-bit address `addr`
/// held in R2:R3 (`MOV R2`, `MOV R3`, `LDG.E R4, [R2.64]`): an address no
/// storage buffer route proves, so it goes to the device as it is.
fn raw_load(addr: u64) -> relift_gpu_nv::program::Program {
    let mov = |d: u64, v: u64| sass(0x002, 4, &[(16, 8, d), (32, 32, v), (72, 4, 0xf)]);
    let ldg = sass(
        0x181,
        1,
        &[(16, 8, 4), (24, 8, 2), (72, 1, 1), (73, 3, 4), (81, 3, 7)],
    );
    let mut b: Vec<u8> = [mov(2, addr & 0xffff_ffff), mov(3, addr >> 32), ldg]
        .iter()
        .flatten()
        .copied()
        .collect();
    b.extend(sass(0x14d, 4, &[(87, 3, 7)]));
    b.extend(sass(0x147, 4, &[(34, 48, 0xffff_ffff_fffc), (87, 3, 7)]));
    relift_gpu_sm86::program::parse(&b)
}

/// Trace mode's `miss` covers compute programs, whose global accesses
/// take the raw device address without a pool search: a load from an
/// address in no pool (the interpreter's base table, which the pool table
/// leaves out) records the address at its instruction, one from a pool
/// (the input region) records nothing, and the loaded value is the same
/// as without the trace.
#[test]
fn trace_miss_records_compute_loads_outside_every_pool() {
    use relift_gpu_nv::translate::TRACE_MISS;
    let host = unmirrored("nvidia");
    let o = Options {
        host: host.clone(),
        trace: Some(Trace::parse("miss").unwrap()),
        ..Options::default()
    };
    let run = |addr: u64| {
        let s = translate_with(&raw_load(addr), &o).unwrap_or_else(|e| panic!("{e}"));
        assert!(
            s.interface.trace_words > 0,
            "the load at {addr:#x} is checked"
        );
        let m = Module::parse(&s.spirv);
        let d = behaviors(&m, &host)[0];
        exec_traced(
            &m,
            d,
            false,
            &[0x1111_1111, 0, 0, 0],
            0,
            s.interface.trace_words,
        )
        .1
    };
    let inside = run(IN);
    assert!(
        inside.iter().all(|&b| b == 0),
        "a load from a pool is no miss"
    );
    let t = run(BASE_TABLE + 0x10);
    let ldg = slot(&t, 2);
    assert_eq!(ldg[0], 1, "one hit at the LDG: {ldg:08x?}");
    assert_eq!(ldg[2], 0x20, "the LDG's PC");
    assert_eq!(ldg[3], TRACE_MISS, "a miss record");
    assert_eq!(ldg[4], 0x10, "the address's low word");
    assert_eq!(&ldg[8..10], &[TRACE_MISS + 1, 4], "the address's high word");
    for k in [0, 1] {
        assert_eq!(slot(&t, k)[0], 0, "the MOVs record nothing");
    }
}

/// A compute load through a storage buffer route (an address a c\[0\]
/// base proves) is not checked: the route's slot holds it.
#[test]
fn trace_miss_leaves_routed_compute_loads_alone() {
    let f = file::load("fadd");
    let p = relift_gpu_sm86::program::parse(&f.variants[0].code);
    let o = Options {
        host: unmirrored("nvidia"),
        trace: Some(Trace::parse("miss").unwrap()),
        ..Options::default()
    };
    let s = translate_with(&p, &o).unwrap();
    assert_eq!(
        s.interface.trace_words, 0,
        "routed loads and stores need no check"
    );
}

#[test]
fn compute_unproven_addresses_follow_remapped_pool_descriptors() {
    let mov = |d, v| sass(0x002, 4, &[(16, 8, d), (32, 32, v), (72, 4, 15)]);
    let store = |a, r, off| {
        sass(
            0x186,
            1,
            &[
                (24, 8, a),
                (32, 8, r),
                (40, 24, off),
                (72, 1, 1),
                (73, 3, 4),
            ],
        )
    };
    let code = [
        mov(2, IN),
        mov(3, IN >> 32),
        mov(6, OUT),
        mov(7, OUT >> 32),
        mov(9, 0x12345678),
        store(6, 9, 16),
        sass(
            0x181,
            1,
            &[(16, 8, 4), (24, 8, 2), (72, 1, 1), (73, 3, 4), (81, 3, 7)],
        ),
        store(6, 4, 0),
        store(2, 9, 4),
        sass(0x14d, 4, &[(87, 3, 7)]),
        sass(0x147, 4, &[(34, 48, 0xffff_ffff_fffc), (87, 3, 7)]),
    ];
    let p = relift_gpu_sm86::program::parse(&code.concat());
    let s = translate_with(
        &p,
        &Options {
            host: unmirrored("nvidia"),
            ..Default::default()
        },
    )
    .unwrap();
    let m = Module::parse(&s.spirv);
    for pool in [None, Some(IN), Some(OUT + 16)] {
        let (out, _) = exec_pools(
            &m,
            (Denorm::Preserve, false),
            false,
            &[0xdeadbeef, 0, 0, 0],
            6,
            pool,
            0,
        );
        if pool == Some(OUT + 16) {
            assert_eq!(out, [0x12345678, 0, 0, 0, 0x12345678, 0x12345678]);
        } else {
            assert_eq!(out, [0xdeadbeef, 0, 0, 0, 0x12345678, 0]);
        }
    }
}
