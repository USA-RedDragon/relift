//! A texture handle from a register names one of 2^20 ids, but the
//! runtime's descriptor arrays hold fewer: an id past them reads the last
//! slot, which the runtime keeps null (zeros), so the id is clamped before
//! the access chain. A sampler id is 12 bits and cannot leave its pool.

mod common;

use relift_gpu_nv::translate::{
    Dim, Kind, SAMPLER_BINDING, TEXTURE_DIMS_BINDING, TEXTURE_SET, texture_binding,
};
use std::collections::HashMap;

fn put(w: u128, lo: u32, len: u32, v: u64) -> u128 {
    let m = ((1u128 << len) - 1) << lo;
    (w & !m) | ((u128::from(v) << lo) & m)
}

const GLSL_U_MIN: u32 = 38;

fn word(op: u32, form: u32, fields: &[(u32, u32, u64)]) -> [u8; 16] {
    let mut w: u128 =
        u128::from(op) | (u128::from(form) << 9) | (7u128 << 12) | (7u128 << 110) | (7u128 << 113);
    for &(lo, len, v) in fields {
        w = put(w, lo, len, v);
    }
    w.to_le_bytes()
}

/// `TEX.B` (the handle in R4) of a float 2D texture into R0..R3.
fn tex_b() -> [u8; 16] {
    let mut w = word(
        0x161,
        5,
        &[
            (16, 8, 0),
            (64, 8, 2),
            (24, 8, 8),
            (32, 8, 4),
            (40, 14, 4),
            (54, 5, 3),
            (72, 4, 0xf),
            (81, 3, 7),
            (84, 3, 1),
            (59, 1, 1),
            (61, 3, 1),
            (87, 3, 1),
        ],
    );
    w[1] = (w[1] & !0x0e) | (1 << 1);
    w
}

struct Spv<'a> {
    w: &'a [u32],
    /// (opcode, words) by result id.
    defs: HashMap<u32, Vec<u32>>,
}

impl<'a> Spv<'a> {
    fn new(w: &'a [u32]) -> Spv<'a> {
        let mut defs = HashMap::new();
        let mut k = 5;
        while k < w.len() {
            let n = ((w[k] >> 16) as usize).max(1);
            let op = w[k] & 0xffff;
            // Result id at word 2 for instructions with a type, word 1 for types and variables.
            let rid = match op {
                // OpExtInst, OpAccessChain, OpLoad, OpBitwiseAnd/Or, OpShiftRightLogical, OpISub,
                // OpArrayLength, OpSelect, OpULessThan, OpIAdd
                12 | 65 | 61 | 199 | 197 | 194 | 130 | 68 | 169 | 176 | 128 => w[k + 2],
                _ => 0,
            };
            if rid != 0 {
                defs.insert(rid, w[k..k + n].to_vec());
            }
            k += n;
        }
        Spv { w, defs }
    }

    /// The variable ids of (set, binding).
    fn var(&self, set: u32, binding: u32) -> Option<u32> {
        let w = self.w;
        let sets: Vec<u32> = (5..w.len())
            .filter(|&k| w[k] & 0xffff == 71 && w[k + 2] == 34 && w[k + 3] == set)
            .map(|k| w[k + 1])
            .collect();
        (5..w.len())
            .find(|&k| {
                w[k] & 0xffff == 71
                    && w[k + 2] == 33
                    && w[k + 3] == binding
                    && sets.contains(&w[k + 1])
            })
            .map(|k| w[k + 1])
    }

    /// The index operand of each access chain into `var`.
    fn indices(&self, var: u32) -> Vec<u32> {
        let w = self.w;
        let mut out = Vec::new();
        let mut k = 5;
        while k < w.len() {
            let n = ((w[k] >> 16) as usize).max(1);
            if w[k] & 0xffff == 65 && w[k + 3] == var {
                out.push(*w[k..k + n].last().unwrap());
            }
            k += n;
        }
        out
    }

    /// Whether `id` is an unsigned minimum.
    fn is_umin(&self, id: u32) -> bool {
        self.defs
            .get(&id)
            .is_some_and(|d| d[0] & 0xffff == 12 && d[4] == GLSL_U_MIN)
    }
}

#[test]
fn a_register_texture_id_is_clamped_to_the_descriptor_array() {
    let b = [tex_b()];
    let mut code = Vec::new();
    for x in &b {
        code.extend(x);
    }
    code.extend(word(0x14d, 4, &[(87, 3, 7)]));
    code.extend(word(0x147, 4, &[(34, 48, 0xffff_ffff_fffc), (87, 3, 7)]));
    let p = relift_gpu_sm86::program::parse(&code);
    let s = common::translate(&p).unwrap_or_else(|e| panic!("{e}"));
    assert!(s.interface.bindless);
    let spv = Spv::new(&s.spirv);
    let arr = spv
        .var(TEXTURE_SET, texture_binding(Kind::Float, Dim::D2))
        .expect("the float 2D texture array");
    let idx = spv.indices(arr);
    assert!(!idx.is_empty(), "the texture is read");
    for i in idx {
        assert!(
            spv.is_umin(i),
            "the id reaches the descriptor array unclamped: {:?}",
            spv.defs.get(&i)
        );
    }
    // The clamp is the dims table's length (the arrays' own), which the runtime keeps in step.
    let dims = spv
        .var(TEXTURE_SET, TEXTURE_DIMS_BINDING)
        .expect("the dimension table");
    assert!(
        spv.defs
            .values()
            .any(|d| d[0] & 0xffff == 68 && d[3] == dims),
        "an OpArrayLength of the table"
    );
}

#[test]
fn a_sampler_id_cannot_leave_the_sampler_array() {
    // handle >> 20 is 12 bits, the pool holds 4096 samplers (8192 with the integer bank).
    let mut code = Vec::new();
    code.extend(tex_b());
    code.extend(word(0x14d, 4, &[(87, 3, 7)]));
    code.extend(word(0x147, 4, &[(34, 48, 0xffff_ffff_fffc), (87, 3, 7)]));
    let p = relift_gpu_sm86::program::parse(&code);
    let s = common::translate(&p).unwrap_or_else(|e| panic!("{e}"));
    let spv = Spv::new(&s.spirv);
    let var = spv
        .var(TEXTURE_SET, SAMPLER_BINDING)
        .expect("the sampler array");
    let idx = spv.indices(var);
    assert!(!idx.is_empty());
    for i in idx {
        let d = spv.defs.get(&i).expect("a computed index");
        // OpShiftRightLogical (194) by 20: at most 4095.
        assert_eq!(d[0] & 0xffff, 194, "{d:?}");
    }
}
