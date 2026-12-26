//! Decoding of Xenos microcode words into [`Program`]s.
//!
//! Words are host-order `u32` values. The console stores microcode as
//! big-endian dwords; [`words_from_be_bytes`] swaps them. A program starts
//! with its control-flow instructions, two 48-bit instructions per three
//! dwords; the ALU and fetch instructions follow, three dwords each, in
//! instruction slots counted from the start of the program (so the first
//! exec's address is also the number of CF dword triples).
//!
//! Every field is decoded, and an encoding no source defines is an
//! [`Error`]: undefined opcodes, reserved bits that are set, fetch
//! selectors and filters out of range, export registers the stage lacks.

use crate::isa::{
    AllocKind, Alu, Branch, Cf, CfOp, Dim, DstSel, Exec, ExecCond, Export, Fetch, FetchOp, Filter,
    ScalarOp, Src, Stage, TextureFetch, VectorOp, VertexFetch, VertexFormat,
};
use std::fmt;

/// A decoding error: what and where.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Error {
    pub at: Where,
    pub what: String,
}

/// The place of a decoding error.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Where {
    /// CF instruction index.
    Cf(usize),
    /// ALU or fetch instruction slot.
    Slot(usize),
    Program,
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self.at {
            Where::Cf(i) => write!(f, "cf {i}: {}", self.what),
            Where::Slot(i) => write!(f, "slot {i}: {}", self.what),
            Where::Program => write!(f, "{}", self.what),
        }
    }
}

impl std::error::Error for Error {}

/// What an instruction slot of a program holds.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Slot {
    /// Part of the control-flow program.
    Cf,
    Alu(Alu),
    Fetch(Fetch),
    /// No exec reaches the slot.
    Unused,
}

/// A decoded shader program.
#[derive(Clone, Debug, PartialEq)]
pub struct Program {
    pub stage: Stage,
    pub cf: Vec<Cf>,
    /// One entry per three dwords of the program.
    pub slots: Vec<Slot>,
}

/// One ALU or fetch instruction an exec runs.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Instr<'a> {
    Alu(&'a Alu),
    Fetch(&'a Fetch),
}

impl Program {
    /// The instructions exec `e` runs, with their slot numbers and
    /// serialize bits.
    pub fn exec_instrs<'a>(&'a self, e: &Exec) -> Vec<(usize, Instr<'a>, bool)> {
        (0..e.count)
            .filter_map(|i| {
                let s = (e.addr + i) as usize;
                let ser = e.is_serialized(i);
                match &self.slots[s] {
                    Slot::Alu(a) => Some((s, Instr::Alu(a), ser)),
                    Slot::Fetch(f) => Some((s, Instr::Fetch(f), ser)),
                    _ => None,
                }
            })
            .collect()
    }
}

/// Big-endian microcode bytes as host-order words.
pub fn words_from_be_bytes(b: &[u8]) -> Vec<u32> {
    b.as_chunks::<4>()
        .0
        .iter()
        .map(|c| u32::from_be_bytes(*c))
        .collect()
}

fn bits(v: u64, lo: u32, n: u32) -> u32 {
    ((v >> lo) & ((1u64 << n) - 1)) as u32
}

fn sbits(v: u32, lo: u32, n: u32) -> i32 {
    let x = (v >> lo) & ((1u32 << n) - 1);
    ((x << (32 - n)) as i32) >> (32 - n)
}

fn reserved(v: u64, lo: u32, n: u32, name: &str) -> Result<(), String> {
    match (v >> lo) & ((1u64 << n) - 1) {
        0 => Ok(()),
        x => Err(format!("reserved {name} bits {lo}..{} are {x:#x}", lo + n)),
    }
}

/// Splits three dwords into their two 48-bit CF instructions.
pub fn cf_pair(w: [u32; 3]) -> [u64; 2] {
    let a = u64::from(w[0]) | (u64::from(w[1] & 0xffff) << 32);
    let b = u64::from(w[1] >> 16) | (u64::from(w[2]) << 16);
    [a, b]
}

/// Decodes one 48-bit CF instruction.
pub fn decode_cf(v: u64) -> Result<Cf, String> {
    let op = CfOp::from_bits(bits(v, 44, 4)).ok_or("bad CF opcode")?;
    let abs_addr = bits(v, 43, 1) != 0;
    let flag = |lo| bits(v, lo, 1) != 0;
    Ok(match op {
        CfOp::Nop | CfOp::MarkVsFetchDone => {
            reserved(v, 0, 44, op.name())?;
            if op == CfOp::Nop {
                Cf::Nop
            } else {
                Cf::MarkVsFetchDone
            }
        }
        _ if op.is_exec() => {
            let count = bits(v, 12, 3);
            if count > 6 {
                return Err(format!("exec count {count} exceeds the 6 sequence slots"));
            }
            let sequence = bits(v, 16, 12);
            if sequence >> (2 * count) != 0 {
                return Err(format!(
                    "sequence {sequence:#x} has bits past count {count}"
                ));
            }
            let (cond, pred_clean) = match op {
                CfOp::Exec | CfOp::ExecEnd => {
                    reserved(v, 34, 7, "exec")?;
                    reserved(v, 42, 1, "exec")?;
                    (ExecCond::Always, flag(41))
                }
                CfOp::CondExecPred | CfOp::CondExecPredEnd => {
                    reserved(v, 34, 7, "exec")?;
                    (ExecCond::Pred { value: flag(42) }, flag(41))
                }
                _ => {
                    let b = ExecCond::Bool {
                        index: bits(v, 34, 8),
                        value: flag(42),
                    };
                    let clean = matches!(op, CfOp::CondExecPredClean | CfOp::CondExecPredCleanEnd);
                    (b, clean)
                }
            };
            Cf::Exec(Exec {
                op,
                addr: bits(v, 0, 12),
                count,
                is_yield: flag(15),
                sequence,
                vc: bits(v, 28, 6),
                cond,
                pred_clean,
                abs_addr,
            })
        }
        CfOp::LoopStart => {
            reserved(v, 14, 2, "loop_start")?;
            reserved(v, 21, 22, "loop_start")?;
            Cf::LoopStart {
                addr: bits(v, 0, 13),
                loop_id: bits(v, 16, 5),
                repeat: flag(13),
                abs_addr,
            }
        }
        CfOp::LoopEnd => {
            reserved(v, 13, 3, "loop_end")?;
            reserved(v, 22, 20, "loop_end")?;
            Cf::LoopEnd {
                addr: bits(v, 0, 13),
                loop_id: bits(v, 16, 5),
                pred_break: flag(21),
                value: flag(42),
                abs_addr,
            }
        }
        CfOp::CondCall | CfOp::CondJmp => {
            let top = if op == CfOp::CondCall { 34 } else { 33 };
            reserved(v, 15, top - 15, op.name())?;
            let branch = Branch {
                unconditional: flag(13),
                predicated: flag(14),
                bool_index: bits(v, 34, 8),
                value: flag(42),
            };
            let addr = bits(v, 0, 13);
            if op == CfOp::CondCall {
                Cf::CondCall {
                    addr,
                    branch,
                    abs_addr,
                }
            } else {
                Cf::CondJmp {
                    addr,
                    branch,
                    direction: flag(33),
                    abs_addr,
                }
            }
        }
        CfOp::Return => {
            reserved(v, 0, 43, "return")?;
            Cf::Return { abs_addr }
        }
        CfOp::Alloc => {
            reserved(v, 3, 37, "alloc")?;
            Cf::Alloc {
                kind: AllocKind::from_bits(bits(v, 41, 2)),
                size: bits(v, 0, 3),
                no_serial: flag(40),
                alloc_mode: flag(43),
            }
        }
        _ => unreachable!(),
    })
}

/// Decodes one ALU instruction for `stage`.
pub fn decode_alu(w: [u32; 3], stage: Stage) -> Result<Alu, String> {
    let (d0, d1, d2) = (u64::from(w[0]), u64::from(w[1]), u64::from(w[2]));
    let vop = bits(d2, 24, 5);
    let vector_op = VectorOp::from_bits(vop).ok_or_else(|| format!("bad vector opcode {vop}"))?;
    let sop = bits(d0, 26, 6);
    let scalar_op = ScalarOp::from_bits(sop).ok_or_else(|| format!("bad scalar opcode {sop}"))?;
    let src = |i: u32| Src {
        temp: bits(d2, 31 - i, 1) != 0,
        reg: bits(d2, 16 - 8 * i, 8),
        swizzle: bits(d1, 16 - 8 * i, 8),
        negate: bits(d1, 26 - i, 1) != 0,
    };
    let a = Alu {
        vector_op,
        scalar_op,
        vector_dest: bits(d0, 0, 6),
        vector_dest_rel: bits(d0, 6, 1) != 0,
        abs_constants: bits(d0, 7, 1) != 0,
        scalar_dest: bits(d0, 8, 6),
        scalar_dest_rel: bits(d0, 14, 1) != 0,
        export: bits(d0, 15, 1) != 0,
        vector_mask: bits(d0, 16, 4),
        scalar_mask: bits(d0, 20, 4),
        vector_clamp: bits(d0, 24, 1) != 0,
        scalar_clamp: bits(d0, 25, 1) != 0,
        src: [src(0), src(1), src(2)],
        pred_value: bits(d1, 27, 1) != 0,
        predicated: bits(d1, 28, 1) != 0,
        const_a0: bits(d1, 29, 1) != 0,
        const1_rel: bits(d1, 30, 1) != 0,
        const0_rel: bits(d1, 31, 1) != 0,
    };
    if a.export {
        if a.vector_dest_rel {
            return Err("an export destination cannot be relative".into());
        }
        if Export::from_reg(stage, a.vector_dest).is_none() {
            return Err(format!(
                "export register {} does not exist in a {stage:?} shader",
                a.vector_dest
            ));
        }
    }
    Ok(a)
}

fn dst_sels(v: u32) -> Result<[DstSel; 4], String> {
    let mut out = [DstSel::Keep; 4];
    for (i, o) in out.iter_mut().enumerate() {
        let s = (v >> (3 * i)) & 7;
        *o = DstSel::from_bits(s).ok_or_else(|| format!("bad destination select {s}"))?;
    }
    Ok(out)
}

/// Decodes one fetch instruction.
pub fn decode_fetch(w: [u32; 3]) -> Result<Fetch, String> {
    let (d0, d1, d2) = (u64::from(w[0]), u64::from(w[1]), u64::from(w[2]));
    let opc = bits(d0, 0, 5);
    let op = FetchOp::from_bits(opc).ok_or_else(|| format!("bad fetch opcode {opc}"))?;
    let dst_sel = dst_sels(bits(d1, 0, 12))?;
    let predicated = bits(d1, 31, 1) != 0;
    let pred_value = bits(d2, 31, 1) != 0;
    if op == FetchOp::Vertex {
        if bits(d0, 19, 1) != 1 {
            return Err("vertex fetch must_be_one bit is clear".into());
        }
        let sel = bits(d0, 25, 2);
        if sel == 3 {
            return Err("vertex fetch constant select 3".into());
        }
        reserved(d1, 22, 2, "vertex fetch")?;
        let f = bits(d1, 16, 6);
        let format = VertexFormat::from_bits(f).ok_or_else(|| format!("bad vertex format {f}"))?;
        return Ok(Fetch::Vertex(VertexFetch {
            src: bits(d0, 5, 6),
            src_rel: bits(d0, 11, 1) != 0,
            dst: bits(d0, 12, 6),
            dst_rel: bits(d0, 18, 1) != 0,
            constant: bits(d0, 20, 5) * 3 + sel,
            prefetch: bits(d0, 27, 3),
            src_comp: bits(d0, 30, 2),
            dst_sel,
            signed: bits(d1, 12, 1) != 0,
            unnormalized: bits(d1, 13, 1) != 0,
            signed_rf_no_zero: bits(d1, 14, 1) != 0,
            index_rounded: bits(d1, 15, 1) != 0,
            format,
            exp_adjust: sbits(w[1], 24, 6),
            mini: bits(d1, 30, 1) != 0,
            stride: bits(d2, 0, 8),
            offset: sbits(w[2], 8, 23),
            predicated,
            pred_value,
        }));
    }
    let filt = |lo: u32, name: &str| -> Result<Filter, String> {
        let f = Filter::from_bits(bits(d1, lo, 2));
        if f == Filter::BaseMap {
            return Err(format!(
                "{name} filter BASEMAP applies only to the mip filter"
            ));
        }
        Ok(f)
    };
    let aniso = bits(d1, 18, 3);
    if aniso == 6 {
        return Err("bad aniso filter 6".into());
    }
    let arbitrary = bits(d1, 21, 3);
    if arbitrary == 6 {
        return Err("bad arbitrary filter 6".into());
    }
    reserved(d1, 30, 1, "texture fetch")?;
    reserved(d2, 9, 5, "texture fetch")?;
    let sw = bits(d0, 26, 6);
    Ok(Fetch::Texture(TextureFetch {
        op,
        src: bits(d0, 5, 6),
        src_rel: bits(d0, 11, 1) != 0,
        dst: bits(d0, 12, 6),
        dst_rel: bits(d0, 18, 1) != 0,
        fetch_valid_only: bits(d0, 19, 1) != 0,
        constant: bits(d0, 20, 5),
        unnormalized: bits(d0, 25, 1) != 0,
        src_comp: [sw & 3, (sw >> 2) & 3, (sw >> 4) & 3],
        dst_sel,
        mag: filt(12, "mag")?,
        min: filt(14, "min")?,
        mip: Filter::from_bits(bits(d1, 16, 2)),
        aniso,
        arbitrary,
        vol_mag: filt(24, "vol_mag")?,
        vol_min: filt(26, "vol_min")?,
        use_comp_lod: bits(d1, 28, 1) != 0,
        use_reg_lod: bits(d1, 29, 1) != 0,
        use_reg_gradients: bits(d2, 0, 1) != 0,
        center: bits(d2, 1, 1) != 0,
        lod_bias: sbits(w[2], 2, 7),
        dim: Dim::from_bits(bits(d2, 14, 2)),
        offset: [sbits(w[2], 16, 5), sbits(w[2], 21, 5), sbits(w[2], 26, 5)],
        predicated,
        pred_value,
    }))
}

fn triple(words: &[u32], slot: usize) -> [u32; 3] {
    [words[3 * slot], words[3 * slot + 1], words[3 * slot + 2]]
}

/// Decodes a whole program: its CF instructions up to the first instruction
/// slot an exec uses, then every slot an exec reaches.
pub fn decode(words: &[u32], stage: Stage) -> Result<Program, Error> {
    let prog = |what: String| Error {
        at: Where::Program,
        what,
    };
    if !words.len().is_multiple_of(3) {
        return Err(prog(format!(
            "{} words is not a multiple of 3",
            words.len()
        )));
    }
    let nslots = words.len() / 3;
    let mut limit = nslots;
    let mut cf = Vec::new();
    let mut pair = 0;
    while pair < limit {
        for v in cf_pair(triple(words, pair)) {
            let at = Where::Cf(cf.len());
            let c = decode_cf(v).map_err(|what| Error { at, what })?;
            if let Cf::Exec(e) = &c
                && e.count > 0
            {
                if (e.addr as usize) <= pair {
                    return Err(Error {
                        at,
                        what: format!("exec address {} is inside the CF program", e.addr),
                    });
                }
                limit = limit.min(e.addr as usize);
            }
            cf.push(c);
        }
        pair += 1;
    }
    if !cf.iter().any(|c| matches!(c, Cf::Exec(_))) {
        return Err(prog("the program has no exec".into()));
    }
    let mut slots = vec![Slot::Unused; nslots];
    for s in slots.iter_mut().take(pair) {
        *s = Slot::Cf;
    }
    let n = cf.len() as u32;
    for (i, c) in cf.iter().enumerate() {
        let at = Where::Cf(i);
        let target = match c {
            Cf::LoopStart { addr, .. }
            | Cf::LoopEnd { addr, .. }
            | Cf::CondCall { addr, .. }
            | Cf::CondJmp { addr, .. } => Some(*addr),
            _ => None,
        };
        if let Some(t) = target
            && t > n
        {
            return Err(Error {
                at,
                what: format!("target {t} is past the {n} CF instructions"),
            });
        }
        let Cf::Exec(e) = c else { continue };
        if (e.addr + e.count) as usize > nslots {
            return Err(Error {
                at,
                what: format!("exec runs past the {nslots} slots"),
            });
        }
        for k in 0..e.count {
            let s = (e.addr + k) as usize;
            let at = Where::Slot(s);
            let w = triple(words, s);
            let new = if e.is_fetch(k) {
                Slot::Fetch(decode_fetch(w).map_err(|what| Error { at, what })?)
            } else {
                Slot::Alu(decode_alu(w, stage).map_err(|what| Error { at, what })?)
            };
            match slots[s] {
                Slot::Unused => slots[s] = new,
                old if old == new => {}
                _ => {
                    return Err(Error {
                        at,
                        what: "execs read the slot as both ALU and fetch".into(),
                    });
                }
            }
        }
    }
    Ok(Program { stage, cf, slots })
}
