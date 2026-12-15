//! The hand-written bit reversal of a Maxwell-style compiler (a 16 bit
//! rotate, then four mask, shift and add swaps of 1, 2, 4 and 8 bits)
//! translates to one `OpBitReverse`. Each test runs the translation in the
//! SPIR-V interpreter on many inputs, against `u32::reverse_bits` and
//! against the translation that keeps the operations
//! (`Options::no_bit_reverse_idiom`): the results must be identical, and a
//! program that is not the idiom must not change.

mod common;
#[path = "kat/file.rs"]
mod file;

use common::translate_with;
use relift_gpu_nv::translate::{
    COMPUTE_BASE_BYTES, COMPUTE_BASE_TABLE_BINDING, Options, POOL_ARRAY_BINDING, POOL_SET,
    POOL_TABLE_BINDING, POOL_TABLE_FIRST, POOL_TABLE_STRIDE, compute_base_binding,
};
use relift_gpu_spvi::{Denorm, Env, Memory, Module, Run};
use std::collections::HashMap;

const CBUF: u64 = 0x1_0000_0000;
const IN: u64 = 0x2_0000_0000;
const OUT: u64 = 0x3_0000_0000;
const BASE_TABLE: u64 = 0x4_0000_0000;
const POOL_TABLE: u64 = 0x5_0000_0000;

/// The result register of the kat program tail (`STG [R8.64], R12`).
const RESULT: u8 = 12;
const A: u8 = 14;
const B: u8 = 15;
const X: u8 = 4;

type W = [u8; 16];

fn put(w: u128, lo: u32, len: u32, v: u64) -> u128 {
    let m = ((1u128 << len) - 1) << lo;
    (w & !m) | ((u128::from(v) << lo) & m)
}

/// `SHF.L.U32.HI Rd, Ra, imm, Rc`.
fn shf_l_hi(d: u8, a: u8, imm: u32, c: u8) -> W {
    let w = 0x000f_e200_0001_060c_0000_0010_0c12_7819u128;
    let w = put(w, 16, 8, d.into());
    let w = put(w, 24, 8, a.into());
    let w = put(w, 32, 32, imm.into());
    put(w, 64, 8, c.into()).to_le_bytes()
}

/// `SHF.R.U32.HI Rd, RZ, imm, Rc`.
fn shf_r_hi(d: u8, imm: u32, c: u8) -> W {
    let w = 0x000f_c800_0001_1613_0000_0001_ff13_7819u128;
    let w = put(w, 16, 8, d.into());
    let w = put(w, 32, 32, imm.into());
    put(w, 64, 8, c.into()).to_le_bytes()
}

/// `LOP3.LUT Rd, Ra, imm, RZ, 0xc0` (`Ra & imm`).
fn and_imm(d: u8, a: u8, imm: u32) -> W {
    let w = 0x000f_c400_078e_c0ff_aaaa_aaaa_1213_7812u128;
    let w = put(w, 16, 8, d.into());
    let w = put(w, 24, 8, a.into());
    put(w, 32, 32, imm.into()).to_le_bytes()
}

/// `LEA Rd, Ra, Rb, shift` (`(Ra << shift) + Rb`).
fn lea(d: u8, a: u8, b: u8, shift: u64) -> W {
    let w = 0x000f_c800_078e_08ff_0000_0013_1212_7211u128;
    let w = put(w, 16, 8, d.into());
    let w = put(w, 24, 8, a.into());
    let w = put(w, 32, 8, b.into());
    put(w, 75, 5, shift).to_le_bytes()
}

/// The idiom as a compiler lays it out, with `fin` for the last result.
fn idiom(fin: u8) -> Vec<W> {
    let mut v = vec![shf_l_hi(A, X, 0x10, X)];
    let stages = [
        (0xaaaa_aaaau32, 0x5555_5555u32, 1u32),
        (0xcccc_ccccu32, 0x3333_3333u32, 2),
        (0xf0f0_f0f0u32, 0x0f0f_0f0fu32, 4),
        (0xff00_ff00u32, 0x00ff_00ffu32, 8),
    ];
    for (k, &(hi, lo, sh)) in stages.iter().enumerate() {
        v.push(and_imm(B, A, hi));
        v.push(and_imm(A, A, lo));
        v.push(shf_r_hi(B, sh, B));
        v.push(lea(if k == 3 { fin } else { A }, A, B, u64::from(sh)));
    }
    v
}

/// The kat prefix (loads R4..R7 from the input row, R8 the output address)
/// and tail (`STG [R8.64], R12`, `EXIT`, `BRA`) of `tests/kat/int.kat`.
fn frame() -> (Vec<u8>, Vec<u8>) {
    let name = file::names()
        .into_iter()
        .find(|name| name == "int")
        .expect("integer KAT family");
    let f = file::load(&name);
    let v = f
        .variants
        .iter()
        .find(|v| v.label == "IMAD")
        .expect("the IMAD variant");
    let n = v.code.len();
    (v.code[..192].to_vec(), v.code[n - 48..].to_vec())
}

fn program(body: &[W]) -> relift_gpu_nv::program::Program {
    let (pre, tail) = frame();
    let mut b = pre;
    for w in body {
        b.extend(w);
    }
    b.extend(tail);
    relift_gpu_sm86::program::parse(&b)
}

fn spirv_ops(words: &[u32]) -> Vec<u32> {
    let mut ops = Vec::new();
    let mut k = 5;
    while k < words.len() {
        ops.push(words[k] & 0xffff);
        k += ((words[k] >> 16) as usize).max(1);
    }
    ops
}

const BIT_REVERSE: u32 = 204;

/// (translation, number of `OpBitReverse`) with the idiom on or off.
fn translated(body: &[W], idiom_on: bool) -> (Vec<u32>, usize) {
    let p = program(body);
    let o = Options {
        no_bit_reverse_idiom: !idiom_on,
        ..Options::default()
    };
    let s = translate_with(&p, &o).unwrap_or_else(|e| panic!("{e}"));
    let n = spirv_ops(&s.spirv)
        .iter()
        .filter(|&&o| o == BIT_REVERSE)
        .count();
    (s.spirv, n)
}

fn exec(m: &Module, row: &[u32; 4]) -> u32 {
    let mut cb = vec![0u8; 0x10000];
    for k in 0..3 {
        cb[4 * k..4 * k + 4].copy_from_slice(&1u32.to_le_bytes());
    }
    cb[0x160..0x168].copy_from_slice(&IN.to_le_bytes());
    cb[0x168..0x170].copy_from_slice(&OUT.to_le_bytes());
    let input: Vec<u8> = row.iter().flat_map(|x| x.to_le_bytes()).collect();
    let mut uniforms = HashMap::from([
        ((1, 0), CBUF),
        ((1, COMPUTE_BASE_TABLE_BINDING), BASE_TABLE),
    ]);
    let mut table = vec![0u8; 0x10000];
    for off in (0x10..COMPUTE_BASE_BYTES).step_by(8) {
        let o = off as usize;
        let addr = u64::from_le_bytes(cb[o..o + 8].try_into().unwrap());
        if addr != 0 {
            uniforms.insert((1, compute_base_binding(off)), addr);
            let w = o / 8 * 4;
            table[w..w + 4].copy_from_slice(&(addr as u32).to_le_bytes());
        }
    }
    let mut pool_table = vec![0u8; 4 * (POOL_TABLE_FIRST + 2 * POOL_TABLE_STRIDE) as usize];
    let mut arrays = HashMap::new();
    pool_table[..4].copy_from_slice(&2u32.to_le_bytes());
    for (k, (at, size)) in [(IN, 16u32), (OUT, 64)].into_iter().enumerate() {
        let w = 4 * (POOL_TABLE_FIRST + POOL_TABLE_STRIDE * k as u32) as usize;
        pool_table[w..w + 8].copy_from_slice(&at.to_le_bytes());
        pool_table[w + 8..w + 12].copy_from_slice(&size.to_le_bytes());
        arrays.insert((POOL_SET, POOL_ARRAY_BINDING, k as u64), at);
    }
    uniforms.insert((POOL_SET, POOL_TABLE_BINDING), POOL_TABLE);
    let mem = Memory {
        regions: vec![
            (CBUF, cb),
            (IN, input),
            (OUT, vec![0; 64]),
            (BASE_TABLE, table),
            (POOL_TABLE, pool_table),
        ],
    };
    let env = Env {
        denorm: Denorm::Preserve,
        canonical_nan: false,
        mul_zero_positive: false,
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
    let mut r = Run::new(m, &env, mem);
    r.main();
    r.mem.read(OUT, 4) as u32
}

/// Inputs: the edges, every single bit, and a fixed pseudo-random run.
fn values() -> Vec<u32> {
    let mut v = vec![
        0,
        u32::MAX,
        0x8000_0000,
        1,
        0xaaaa_aaaa,
        0x5555_5555,
        0x1234_5678,
    ];
    let family = file::load("int");
    for row in family.rows.iter().take(16) {
        v.extend_from_slice(&row[..family.nin]);
    }
    v.extend((0..32).map(|k| 1u32 << k));
    v.extend((0..32).map(|k| !(1u32 << k)));
    let mut s = 0x9e37_79b9u32;
    for _ in 0..600 {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        v.push(s);
    }
    v
}

fn run_all(spirv: &[u32]) -> Vec<u32> {
    let m = Module::parse(spirv);
    values().iter().map(|&x| exec(&m, &[x, 0, 0, 0])).collect()
}

#[test]
fn the_compiler_idiom_is_one_exact_bit_reverse() {
    let body = idiom(RESULT);
    let (on, n_on) = translated(&body, true);
    let (off, n_off) = translated(&body, false);
    assert_eq!(n_off, 0, "the control keeps the operations");
    assert_eq!(n_on, 1, "one OpBitReverse for the idiom");
    let kept = run_all(&off);
    let got = run_all(&on);
    let want: Vec<u32> = values().iter().map(|x| x.reverse_bits()).collect();
    assert_eq!(kept, want, "the operations are a bit reversal");
    assert_eq!(got, kept, "the OpBitReverse is bit for bit the operations");
}

#[test]
fn unrelated_instructions_between_the_steps_do_not_hide_it() {
    let mut body = idiom(RESULT);
    // The compiler's scheduler puts other work (here `R13 = R5 & imm`) anywhere in the run.
    body.insert(3, and_imm(13, 5, 0xff));
    body.insert(9, and_imm(13, 5, 0xf0));
    body.insert(14, and_imm(13, 6, 0x0f));
    let (on, n_on) = translated(&body, true);
    let (off, _) = translated(&body, false);
    assert_eq!(n_on, 1);
    assert_eq!(run_all(&on), run_all(&off));
}

#[test]
fn another_write_to_a_temporary_inside_the_run_is_left_alone() {
    let mut body = idiom(RESULT);
    // `B = R5 & imm` between the second mask and its shift: the shift no longer reads B of the mask.
    body.insert(7, and_imm(B, 5, 0xffff));
    let (on, n_on) = translated(&body, true);
    let (off, _) = translated(&body, false);
    assert_eq!(n_on, 0, "not the idiom");
    assert_eq!(on, off, "the translation is unchanged");
}

#[test]
fn a_different_mask_or_shift_is_left_alone() {
    let mut mask = idiom(RESULT);
    mask[6] = and_imm(A, A, 0x3333_3332);
    let mut shift = idiom(RESULT);
    shift[8] = lea(A, A, B, 3);
    let mut rot = idiom(RESULT);
    rot[0] = shf_l_hi(A, X, 0x0f, X);
    for (name, body) in [("mask", mask), ("shift", shift), ("rotate", rot)] {
        let (on, n_on) = translated(&body, true);
        let (off, _) = translated(&body, false);
        assert_eq!(n_on, 0, "{name}");
        assert_eq!(on, off, "{name}");
    }
}

#[test]
fn a_guarded_step_is_left_alone() {
    let mut body = idiom(RESULT);
    let g = u128::from_le_bytes(body[6]);
    body[6] = put(g, 12, 3, 0).to_le_bytes();
    let (on, n_on) = translated(&body, true);
    let (off, _) = translated(&body, false);
    assert_eq!(n_on, 0);
    assert_eq!(on, off);
}
