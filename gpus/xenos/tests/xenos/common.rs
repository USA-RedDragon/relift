//! Hand encoders for Xenos microcode, written from the bit layouts of
//! Mesa's `instr-a2xx.h` and the Xenos differences in README.md, with no
//! use of the crate's decoder. Every field is a raw number.

/// Sets `n` bits at `lo` of `v` to `x`, which must fit.
pub fn put(v: u64, lo: u32, n: u32, x: u64) -> u64 {
    assert!(x < (1u64 << n), "{x:#x} does not fit {n} bits");
    (v & !(((1u64 << n) - 1) << lo)) | (x << lo)
}

/// An exec-family CF instruction.
pub fn exec(op: u64, addr: u64, count: u64, seq: u64) -> u64 {
    let v = put(0, 44, 4, op);
    let v = put(v, 0, 12, addr);
    let v = put(v, 12, 3, count);
    put(v, 16, 12, seq)
}

/// `LOOP_START` (7) or `LOOP_END` (8).
pub fn looped(op: u64, addr: u64, id: u64) -> u64 {
    put(put(put(0, 44, 4, op), 0, 13, addr), 16, 5, id)
}

/// `COND_CALL` (9) or `COND_JMP` (11).
pub fn branch(op: u64, addr: u64) -> u64 {
    put(put(0, 44, 4, op), 0, 13, addr)
}

pub fn alloc(kind: u64, size: u64) -> u64 {
    put(put(put(0, 44, 4, 12), 41, 2, kind), 0, 3, size)
}

/// Packs two 48-bit CF instructions into three dwords.
pub fn pack(a: u64, b: u64) -> [u32; 3] {
    [
        a as u32,
        ((a >> 32) as u32 & 0xffff) | ((b as u32 & 0xffff) << 16),
        (b >> 16) as u32,
    ]
}

/// A program: the CF instructions padded to pairs with `NOP`, then the
/// instruction slots.
pub fn program(cf: &[u64], slots: &[[u32; 3]]) -> Vec<u32> {
    let mut w = Vec::new();
    for p in cf.chunks(2) {
        w.extend(pack(p[0], p.get(1).copied().unwrap_or(0)));
    }
    for s in slots {
        w.extend(s);
    }
    w
}

/// The CF pair count of `n` CF instructions, so the first slot address.
pub fn first_slot(n: usize) -> u64 {
    n.div_ceil(2) as u64
}

/// Raw ALU fields; `src` index 0 is `src1`.
#[derive(Clone, Copy, Debug, Default)]
pub struct AluW {
    pub vop: u32,
    pub sop: u32,
    pub vdst: u32,
    pub vdst_rel: u32,
    pub abs_c: u32,
    pub sdst: u32,
    pub sdst_rel: u32,
    pub export: u32,
    pub vmask: u32,
    pub smask: u32,
    pub vclamp: u32,
    pub sclamp: u32,
    pub swz: [u32; 3],
    pub neg: [u32; 3],
    pub pred_value: u32,
    pub predicated: u32,
    pub const_a0: u32,
    pub c1rel: u32,
    pub c0rel: u32,
    pub reg: [u32; 3],
    pub temp: [u32; 3],
}

impl AluW {
    /// `vop` with temporary sources R1, R2, R3, identity swizzles and full
    /// masks to R0, scalar `sop` to R4.x.
    pub fn op(vop: u32, sop: u32) -> AluW {
        AluW {
            vop,
            sop,
            vmask: 0xf,
            smask: 1,
            sdst: 4,
            reg: [1, 2, 3],
            temp: [1, 1, 1],
            ..AluW::default()
        }
    }

    pub fn words(&self) -> [u32; 3] {
        let d0 = self.vdst
            | self.vdst_rel << 6
            | self.abs_c << 7
            | self.sdst << 8
            | self.sdst_rel << 14
            | self.export << 15
            | self.vmask << 16
            | self.smask << 20
            | self.vclamp << 24
            | self.sclamp << 25
            | self.sop << 26;
        let d1 = self.swz[2]
            | self.swz[1] << 8
            | self.swz[0] << 16
            | self.neg[2] << 24
            | self.neg[1] << 25
            | self.neg[0] << 26
            | self.pred_value << 27
            | self.predicated << 28
            | self.const_a0 << 29
            | self.c1rel << 30
            | self.c0rel << 31;
        let d2 = self.reg[2]
            | self.reg[1] << 8
            | self.reg[0] << 16
            | self.vop << 24
            | self.temp[2] << 29
            | self.temp[1] << 30
            | self.temp[0] << 31;
        [d0, d1, d2]
    }
}

/// The identity fetch destination select `xyzw`.
pub const DST_XYZW: u32 = (1 << 3) | (2 << 6) | (3 << 9);

/// Raw vertex fetch fields.
#[derive(Clone, Copy, Debug)]
pub struct VtxW {
    pub src: u32,
    pub src_rel: u32,
    pub dst: u32,
    pub dst_rel: u32,
    pub must1: u32,
    pub cidx: u32,
    pub csel: u32,
    pub prefetch: u32,
    pub src_comp: u32,
    pub dst_sel: u32,
    pub signed: u32,
    pub unnorm: u32,
    pub rf: u32,
    pub round: u32,
    pub format: u32,
    pub exp: u32,
    pub mini: u32,
    pub predicated: u32,
    pub stride: u32,
    pub offset: u32,
    pub pred_value: u32,
}

impl Default for VtxW {
    fn default() -> VtxW {
        VtxW {
            src: 0,
            src_rel: 0,
            dst: 1,
            dst_rel: 0,
            must1: 1,
            cidx: 0,
            csel: 0,
            prefetch: 0,
            src_comp: 0,
            dst_sel: DST_XYZW,
            signed: 0,
            unnorm: 0,
            rf: 0,
            round: 0,
            format: 38,
            exp: 0,
            mini: 0,
            predicated: 0,
            stride: 4,
            offset: 0,
            pred_value: 0,
        }
    }
}

impl VtxW {
    pub fn words(&self) -> [u32; 3] {
        let d0 = self.src << 5
            | self.src_rel << 11
            | self.dst << 12
            | self.dst_rel << 18
            | self.must1 << 19
            | self.cidx << 20
            | self.csel << 25
            | self.prefetch << 27
            | self.src_comp << 30;
        let d1 = self.dst_sel
            | self.signed << 12
            | self.unnorm << 13
            | self.rf << 14
            | self.round << 15
            | self.format << 16
            | self.exp << 24
            | self.mini << 30
            | self.predicated << 31;
        let d2 = self.stride | self.offset << 8 | self.pred_value << 31;
        [d0, d1, d2]
    }
}

/// Raw texture fetch fields.
#[derive(Clone, Copy, Debug)]
pub struct TexW {
    pub op: u32,
    pub src: u32,
    pub src_rel: u32,
    pub dst: u32,
    pub dst_rel: u32,
    pub valid_only: u32,
    pub cidx: u32,
    pub unnorm: u32,
    pub src_swz: u32,
    pub dst_sel: u32,
    pub mag: u32,
    pub min: u32,
    pub mip: u32,
    pub aniso: u32,
    pub arb: u32,
    pub vmag: u32,
    pub vmin: u32,
    pub comp_lod: u32,
    pub reg_lod: u32,
    pub predicated: u32,
    pub reg_grad: u32,
    pub center: u32,
    pub lod_bias: u32,
    pub dim: u32,
    pub off: [u32; 3],
    pub pred_value: u32,
}

impl Default for TexW {
    fn default() -> TexW {
        TexW {
            op: 1,
            src: 0,
            src_rel: 0,
            dst: 1,
            dst_rel: 0,
            valid_only: 0,
            cidx: 0,
            unnorm: 0,
            src_swz: (1 << 2) | (2 << 4),
            dst_sel: DST_XYZW,
            mag: 3,
            min: 3,
            mip: 3,
            aniso: 7,
            arb: 7,
            vmag: 3,
            vmin: 3,
            comp_lod: 1,
            reg_lod: 0,
            predicated: 0,
            reg_grad: 0,
            center: 1,
            lod_bias: 0,
            dim: 1,
            off: [0; 3],
            pred_value: 0,
        }
    }
}

impl TexW {
    pub fn words(&self) -> [u32; 3] {
        let d0 = self.op
            | self.src << 5
            | self.src_rel << 11
            | self.dst << 12
            | self.dst_rel << 18
            | self.valid_only << 19
            | self.cidx << 20
            | self.unnorm << 25
            | self.src_swz << 26;
        let d1 = self.dst_sel
            | self.mag << 12
            | self.min << 14
            | self.mip << 16
            | self.aniso << 18
            | self.arb << 21
            | self.vmag << 24
            | self.vmin << 26
            | self.comp_lod << 28
            | self.reg_lod << 29
            | self.predicated << 31;
        let d2 = self.reg_grad
            | self.center << 1
            | self.lod_bias << 2
            | self.dim << 14
            | self.off[0] << 16
            | self.off[1] << 21
            | self.off[2] << 26
            | self.pred_value << 31;
        [d0, d1, d2]
    }
}

/// Every defined vector opcode number.
pub fn vector_ops() -> Vec<u32> {
    (0..30).collect()
}

/// Every defined scalar opcode number.
pub fn scalar_ops() -> Vec<u32> {
    (0..51).filter(|&s| s != 41).collect()
}

/// Every defined fetch opcode number.
pub const FETCH_OPS: [u32; 9] = [0, 1, 16, 17, 18, 19, 24, 25, 26];

/// Every vertex format number.
pub const VERTEX_FORMATS: [u32; 15] = [6, 7, 16, 17, 25, 26, 31, 32, 33, 34, 35, 36, 37, 38, 57];
