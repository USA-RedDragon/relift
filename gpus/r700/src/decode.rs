//! Decoding of R700 microcode into instructions (field layouts from §10 of
//! the R700-Family ISA document).
//!
//! Words are host-order `u32` values: the GPU reads its microcode as
//! little-endian doublewords and a GFD file stores them that way (big-endian
//! guest code byte-swaps them when it loads a program; the GFD parser in
//! [`crate::gfd`] returns them ready).

use crate::isa::{self, AluOp, Unit};
use std::fmt;

/// A decoding error: what and where (byte offset in the program).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Error {
    pub at: usize,
    pub what: String,
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "{:#x}: {}", self.at, self.what)
    }
}

impl std::error::Error for Error {}

fn bits(w: u32, lo: u32, n: u32) -> u32 {
    (w >> lo) & ((1u64 << n) - 1) as u32
}

/// The condition of a CF instruction (CF_WORD1 COND, §10.1).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Cond {
    Active,
    False,
    Bool,
    NotBool,
}

/// Fields common to CF_WORD1 and CF_ALLOC_EXPORT_WORD1 (§10.1).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct CfFlags {
    pub barrier: bool,
    pub whole_quad_mode: bool,
    pub valid_pixel_mode: bool,
    pub end_of_program: bool,
}

/// The kcache lock of an ALU clause (CF_ALU_WORD0/1, §10.1).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Kcache {
    /// Constant buffer (0..15).
    pub bank: u32,
    /// 0 NOP, 1 LOCK_1, 2 LOCK_2, 3 LOCK_LOOP_INDEX.
    pub mode: u32,
    /// First locked line, in lines of 16 constants.
    pub addr: u32,
}

/// An export or memory write (CF_ALLOC_EXPORT_WORD0/1, §10.1).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Export {
    /// CF_INST (39 EXPORT, 40 EXPORT_DONE, 32..38 and 58 memory).
    pub inst: u32,
    pub array_base: u32,
    /// TYPE: for exports 0 PIXEL, 1 POS, 2 PARAM.
    pub ty: u32,
    pub rw_gpr: u32,
    pub rw_rel: bool,
    pub index_gpr: u32,
    pub elem_size: u32,
    pub burst_count: u32,
    /// SEL_X..SEL_W of the SWIZ form (exports), 0..3 elements, 4 zero,
    /// 5 one, 7 masked.
    pub swizzle: [u32; 4],
    /// ARRAY_SIZE and COMP_MASK of the BUF form (memory writes).
    pub array_size: u32,
    pub comp_mask: u32,
}

/// One CF instruction.
#[derive(Clone, Debug, PartialEq)]
pub enum CfKind {
    /// A CF_WORD[0,1] instruction other than a clause.
    Plain {
        inst: u32,
        addr: u32,
        pop_count: u32,
        cf_const: u32,
        cond: Cond,
        call_count: u32,
    },
    /// An ALU clause (CF_ALU_WORD[0,1]).
    Alu {
        inst: u32,
        /// Start, in 64-bit slots from the program start.
        addr: u32,
        /// Slots in the clause.
        count: u32,
        kcache: [Kcache; 2],
        alt_const: bool,
        clause: AluClause,
    },
    /// A texture or vertex fetch clause (CF_WORD[0,1], CF_INST TEX, VTX,
    /// VTX_TC).
    Fetch {
        inst: u32,
        addr: u32,
        count: u32,
        cond: Cond,
        cf_const: u32,
        fetches: Vec<Fetch>,
    },
    Export(Export),
}

#[derive(Clone, Debug, PartialEq)]
pub struct Cf {
    /// Index in the CF program (the CF address in 64-bit units).
    pub index: u32,
    pub words: [u32; 2],
    pub kind: CfKind,
    pub flags: CfFlags,
}

impl Cf {
    /// The instruction's listing name.
    pub fn name(&self) -> &'static str {
        match &self.kind {
            CfKind::Plain { inst, .. } | CfKind::Fetch { inst, .. } => {
                isa::CF_INST[*inst as usize].unwrap_or("CF_RESERVED")
            }
            CfKind::Export(e) => isa::CF_INST[e.inst as usize].unwrap_or("CF_RESERVED"),
            CfKind::Alu { inst, .. } => isa::CF_ALU_INST[*inst as usize].unwrap_or("ALU_RESERVED"),
        }
    }
}

/// One ALU source operand (ALU_WORD0/ALU_WORD1_OP3 SRC fields, §10.2).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Src {
    /// SRC*_SEL (see [`isa::sel`]).
    pub sel: u32,
    pub rel: bool,
    pub chan: u32,
    pub neg: bool,
    /// Only OP2 sources 0 and 1 have it.
    pub abs: bool,
}

/// One ALU instruction (one 64-bit slot).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct AluInst {
    pub words: [u32; 2],
    pub op3: bool,
    /// ALU_INST: OP2 opcode (bits [17:7]) or OP3 opcode (bits [17:13]).
    pub opcode: u32,
    pub op: AluOp,
    pub src: [Src; 3],
    pub index_mode: u32,
    pub pred_sel: u32,
    pub last: bool,
    pub bank_swizzle: u32,
    pub dst_gpr: u32,
    pub dst_rel: bool,
    pub dst_elem: u32,
    pub clamp: bool,
    /// OP2: OMOD (0 off, 1 *2, 2 *4, 3 /2). OP3 carries it in the opcode.
    pub omod: u32,
    /// OP2 WRITE_MASK; OP3 always writes.
    pub write_mask: bool,
    pub update_exec_mask: bool,
    pub update_pred: bool,
}

/// The unit an instruction of a group runs on (§4.4).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Slot {
    X,
    Y,
    Z,
    W,
    T,
}

impl Slot {
    pub fn letter(self) -> char {
        match self {
            Slot::X => 'x',
            Slot::Y => 'y',
            Slot::Z => 'z',
            Slot::W => 'w',
            Slot::T => 't',
        }
    }
    fn of(e: u32) -> Slot {
        [Slot::X, Slot::Y, Slot::Z, Slot::W][e as usize]
    }
}

/// An ALU instruction group: up to five instructions and up to four literal
/// constant doublewords (§4.3).
#[derive(Clone, Debug, PartialEq)]
pub struct AluGroup {
    /// Slot index of the first instruction in the program.
    pub slot: u32,
    pub insts: Vec<(Slot, AluInst)>,
    pub literals: Vec<u32>,
}

#[derive(Clone, Debug, PartialEq, Default)]
pub struct AluClause {
    pub groups: Vec<AluGroup>,
}

/// A vertex fetch (VTX_WORD0..2, §10.3).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct VtxFetch {
    pub inst: u32,
    pub fetch_type: u32,
    pub fetch_whole_quad: bool,
    pub buffer_id: u32,
    pub src_gpr: u32,
    pub src_rel: bool,
    pub src_sel_x: u32,
    pub mega_fetch_count: u32,
    /// VTX_WORD1_SEM SEMANTIC_ID, when inst is SEMANTIC.
    pub semantic_id: u32,
    pub dst_gpr: u32,
    pub dst_rel: bool,
    pub dst_sel: [u32; 4],
    pub use_const_fields: bool,
    pub data_format: u32,
    pub num_format_all: u32,
    pub format_comp_all: bool,
    pub srf_mode_all: bool,
    pub offset: u32,
    pub endian_swap: u32,
    pub const_buf_no_stride: bool,
    pub mega_fetch: bool,
    pub alt_const: bool,
}

/// A texture fetch (TEX_WORD0..2, §10.4).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct TexFetch {
    pub inst: u32,
    pub bc_frac_mode: bool,
    pub fetch_whole_quad: bool,
    pub resource_id: u32,
    pub src_gpr: u32,
    pub src_rel: bool,
    pub alt_const: bool,
    pub dst_gpr: u32,
    pub dst_rel: bool,
    pub dst_sel: [u32; 4],
    /// S3.4 fixed point.
    pub lod_bias: i32,
    /// Bit set: element normalized (COORD_TYPE_X..W).
    pub coord_type: [bool; 4],
    /// S3.1 fixed point.
    pub offset: [i32; 3],
    pub sampler_id: u32,
    pub src_sel: [u32; 4],
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Fetch {
    Vtx { words: [u32; 4], f: VtxFetch },
    Tex { words: [u32; 4], f: TexFetch },
}

/// A decoded program: the CF program with its clauses.
#[derive(Clone, Debug, PartialEq)]
pub struct Program {
    pub cf: Vec<Cf>,
}

fn cond(v: u32) -> Cond {
    [Cond::Active, Cond::False, Cond::Bool, Cond::NotBool][v as usize]
}

fn sext(v: u32, n: u32) -> i32 {
    ((v << (32 - n)) as i32) >> (32 - n)
}

/// Decodes one ALU slot (§10.2). Returns `None` for a reserved opcode.
pub fn decode_alu(w0: u32, w1: u32) -> Option<AluInst> {
    // §4.5: OP3 iff one of ALU_INST's high three bits ([17:15]) is set.
    let op3 = bits(w1, 15, 3) != 0;
    let (opcode, op) = if op3 {
        let o = bits(w1, 13, 5);
        (o, isa::OP3[o as usize]?)
    } else {
        let o = bits(w1, 7, 11);
        (o, *isa::OP2.get(o as usize)?.as_ref()?)
    };
    let src = |sel, rel, chan, neg, abs| Src {
        sel,
        rel,
        chan,
        neg,
        abs,
    };
    let s0 = src(
        bits(w0, 0, 9),
        bits(w0, 9, 1) != 0,
        bits(w0, 10, 2),
        bits(w0, 12, 1) != 0,
        !op3 && bits(w1, 0, 1) != 0,
    );
    let s1 = src(
        bits(w0, 13, 9),
        bits(w0, 22, 1) != 0,
        bits(w0, 23, 2),
        bits(w0, 25, 1) != 0,
        !op3 && bits(w1, 1, 1) != 0,
    );
    let s2 = if op3 {
        src(
            bits(w1, 0, 9),
            bits(w1, 9, 1) != 0,
            bits(w1, 10, 2),
            bits(w1, 12, 1) != 0,
            false,
        )
    } else {
        src(0, false, 0, false, false)
    };
    Some(AluInst {
        words: [w0, w1],
        op3,
        opcode,
        op,
        src: [s0, s1, s2],
        index_mode: bits(w0, 26, 3),
        pred_sel: bits(w0, 29, 2),
        last: bits(w0, 31, 1) != 0,
        bank_swizzle: bits(w1, 18, 3),
        dst_gpr: bits(w1, 21, 7),
        dst_rel: bits(w1, 28, 1) != 0,
        dst_elem: bits(w1, 29, 2),
        clamp: bits(w1, 31, 1) != 0,
        omod: if op3 { 0 } else { bits(w1, 5, 2) },
        write_mask: op3 || bits(w1, 4, 1) != 0,
        update_exec_mask: !op3 && bits(w1, 2, 1) != 0,
        update_pred: !op3 && bits(w1, 3, 1) != 0,
    })
}

/// Assigns each instruction of a group to a unit (§4.4). An instruction
/// goes to ALU.Trans when it is transcendental-only or its element's
/// vector unit is already taken; an ambiguous last slot goes to the vector
/// unit, as the footnote gives for the default
/// CONFIG.ALU_INST_PREFER_VECTOR = 0 (the pseudo-code's "or LAST" term
/// contradicts that footnote and the GX2 compiler's listings, which show a
/// last W instruction on ALU.W).
pub fn assign_units(insts: &[AluInst]) -> Result<Vec<Slot>, String> {
    let mut used = [false; 4];
    let mut trans = false;
    let mut out = Vec::with_capacity(insts.len());
    for (i, inst) in insts.iter().enumerate() {
        let e = inst.dst_elem as usize;
        let t = match inst.op.unit {
            Unit::Trans => true,
            Unit::Vector | Unit::Reduction => false,
            Unit::Any => used[e],
        };
        if t {
            if trans {
                return Err(format!("instruction {i}: ALU.Trans already allocated"));
            }
            trans = true;
            out.push(Slot::T);
        } else {
            if used[e] {
                return Err(format!(
                    "instruction {i}: ALU.{} already allocated",
                    Slot::of(e as u32).letter()
                ));
            }
            used[e] = true;
            out.push(Slot::of(e as u32));
        }
    }
    Ok(out)
}

/// Decodes an ALU clause of `count` slots starting at slot `addr`.
pub fn decode_alu_clause(words: &[u32], addr: u32, count: u32) -> Result<AluClause, Error> {
    let mut groups = Vec::new();
    let end = addr + count;
    let mut s = addr;
    while s < end {
        let start = s;
        let mut insts = Vec::new();
        loop {
            if s >= end {
                return Err(Error {
                    at: 8 * start as usize,
                    what: "ALU group runs past its clause".into(),
                });
            }
            let (w0, w1) = slot(words, s)?;
            let i = decode_alu(w0, w1).ok_or_else(|| Error {
                at: 8 * s as usize,
                what: format!("reserved ALU opcode in {w0:08x} {w1:08x}"),
            })?;
            insts.push(i);
            s += 1;
            if i.last {
                break;
            }
            if insts.len() == 5 {
                return Err(Error {
                    at: 8 * start as usize,
                    what: "ALU group of more than five instructions".into(),
                });
            }
        }
        // §4.7.6: one literal slot if an operand reads literal X or Y,
        // two if any reads Z or W.
        let mut lit_slots = 0;
        for i in &insts {
            for s in i.src.iter().take(i.op.srcs as usize) {
                if s.sel == isa::sel::LITERAL {
                    lit_slots = lit_slots.max(if s.chan >= 2 { 2 } else { 1 });
                }
            }
        }
        let mut literals = Vec::new();
        for _ in 0..lit_slots {
            let (a, b) = slot(words, s)?;
            literals.push(a);
            literals.push(b);
            s += 1;
        }
        let units = assign_units(&insts).map_err(|what| Error {
            at: 8 * start as usize,
            what,
        })?;
        groups.push(AluGroup {
            slot: start,
            insts: units.into_iter().zip(insts).collect(),
            literals,
        });
    }
    Ok(AluClause { groups })
}

fn slot(words: &[u32], s: u32) -> Result<(u32, u32), Error> {
    let i = 2 * s as usize;
    match (words.get(i), words.get(i + 1)) {
        (Some(&a), Some(&b)) => Ok((a, b)),
        _ => Err(Error {
            at: 8 * s as usize,
            what: "program ends inside an instruction".into(),
        }),
    }
}

fn sel4(w: u32, lo: u32) -> [u32; 4] {
    [
        bits(w, lo, 3),
        bits(w, lo + 3, 3),
        bits(w, lo + 6, 3),
        bits(w, lo + 9, 3),
    ]
}

/// Decodes one fetch (16 bytes) of a TEX (`tex`) or VTX clause.
pub fn decode_fetch(w: [u32; 4], tex: bool) -> Fetch {
    let [w0, w1, w2, _] = w;
    if tex {
        Fetch::Tex {
            words: w,
            f: TexFetch {
                inst: bits(w0, 0, 5),
                bc_frac_mode: bits(w0, 5, 1) != 0,
                fetch_whole_quad: bits(w0, 7, 1) != 0,
                resource_id: bits(w0, 8, 8),
                src_gpr: bits(w0, 16, 7),
                src_rel: bits(w0, 23, 1) != 0,
                alt_const: bits(w0, 24, 1) != 0,
                dst_gpr: bits(w1, 0, 7),
                dst_rel: bits(w1, 7, 1) != 0,
                dst_sel: sel4(w1, 9),
                lod_bias: sext(bits(w1, 21, 7), 7),
                coord_type: [
                    bits(w1, 28, 1) != 0,
                    bits(w1, 29, 1) != 0,
                    bits(w1, 30, 1) != 0,
                    bits(w1, 31, 1) != 0,
                ],
                offset: [
                    sext(bits(w2, 0, 5), 5),
                    sext(bits(w2, 5, 5), 5),
                    sext(bits(w2, 10, 5), 5),
                ],
                sampler_id: bits(w2, 15, 5),
                src_sel: sel4(w2, 20),
            },
        }
    } else {
        let inst = bits(w0, 0, 5);
        Fetch::Vtx {
            words: w,
            f: VtxFetch {
                inst,
                fetch_type: bits(w0, 5, 2),
                fetch_whole_quad: bits(w0, 7, 1) != 0,
                buffer_id: bits(w0, 8, 8),
                src_gpr: bits(w0, 16, 7),
                src_rel: bits(w0, 23, 1) != 0,
                src_sel_x: bits(w0, 24, 2),
                mega_fetch_count: bits(w0, 26, 6),
                semantic_id: if inst == 1 { bits(w1, 0, 8) } else { 0 },
                dst_gpr: if inst == 1 { 0 } else { bits(w1, 0, 7) },
                dst_rel: inst != 1 && bits(w1, 7, 1) != 0,
                dst_sel: sel4(w1, 9),
                use_const_fields: bits(w1, 21, 1) != 0,
                data_format: bits(w1, 22, 6),
                num_format_all: bits(w1, 28, 2),
                format_comp_all: bits(w1, 30, 1) != 0,
                srf_mode_all: bits(w1, 31, 1) != 0,
                offset: bits(w2, 0, 16),
                endian_swap: bits(w2, 16, 2),
                const_buf_no_stride: bits(w2, 18, 1) != 0,
                mega_fetch: bits(w2, 19, 1) != 0,
                alt_const: bits(w2, 20, 1) != 0,
            },
        }
    }
}

/// Decodes one CF instruction at CF index `index` (without its clause).
pub fn decode_cf(index: u32, w0: u32, w1: u32) -> Result<Cf, Error> {
    let at = 8 * index as usize;
    let flags = CfFlags {
        barrier: bits(w1, 31, 1) != 0,
        whole_quad_mode: bits(w1, 30, 1) != 0,
        valid_pixel_mode: bits(w1, 22, 1) != 0,
        end_of_program: bits(w1, 21, 1) != 0,
    };
    // CF_ALU_WORD1 CF_INST [29:26] is 8..15, so bit 29 is set in an ALU
    // clause; CF_WORD1 and CF_ALLOC_EXPORT_WORD1 CF_INST [29:23] values are
    // below 64, so bit 29 is clear (§10.1).
    if bits(w1, 29, 1) != 0 {
        let inst = bits(w1, 26, 4);
        if isa::CF_ALU_INST[inst as usize].is_none() {
            return Err(Error {
                at,
                what: format!("reserved CF ALU instruction {inst}"),
            });
        }
        return Ok(Cf {
            index,
            words: [w0, w1],
            kind: CfKind::Alu {
                inst,
                addr: bits(w0, 0, 22),
                count: bits(w1, 18, 7) + 1,
                kcache: [
                    Kcache {
                        bank: bits(w0, 22, 4),
                        mode: bits(w0, 30, 2),
                        addr: bits(w1, 2, 8),
                    },
                    Kcache {
                        bank: bits(w0, 26, 4),
                        mode: bits(w1, 0, 2),
                        addr: bits(w1, 10, 8),
                    },
                ],
                alt_const: bits(w1, 25, 1) != 0,
                clause: AluClause::default(),
            },
            // ALU clause words have no VALID_PIXEL_MODE or EOP (§10.1).
            flags: CfFlags {
                valid_pixel_mode: false,
                end_of_program: false,
                ..flags
            },
        });
    }
    let inst = bits(w1, 23, 7);
    let Some(_) = isa::CF_INST[inst as usize] else {
        return Err(Error {
            at,
            what: format!("reserved CF instruction {inst}"),
        });
    };
    if inst >= 32 {
        let e = Export {
            inst,
            array_base: bits(w0, 0, 13),
            ty: bits(w0, 13, 2),
            rw_gpr: bits(w0, 15, 7),
            rw_rel: bits(w0, 22, 1) != 0,
            index_gpr: bits(w0, 23, 7),
            elem_size: bits(w0, 30, 2),
            burst_count: bits(w1, 17, 4),
            swizzle: sel4(w1, 0),
            array_size: bits(w1, 0, 12),
            comp_mask: bits(w1, 12, 4),
        };
        return Ok(Cf {
            index,
            words: [w0, w1],
            kind: CfKind::Export(e),
            flags,
        });
    }
    let count = (bits(w1, 10, 3) | (bits(w1, 19, 1) << 3)) + 1;
    let kind = match inst {
        1..=3 => CfKind::Fetch {
            inst,
            addr: w0,
            count,
            cond: cond(bits(w1, 8, 2)),
            cf_const: bits(w1, 3, 5),
            fetches: Vec::new(),
        },
        _ => CfKind::Plain {
            inst,
            addr: w0,
            pop_count: bits(w1, 0, 3),
            cf_const: bits(w1, 3, 5),
            cond: cond(bits(w1, 8, 2)),
            call_count: bits(w1, 13, 6),
        },
    };
    Ok(Cf {
        index,
        words: [w0, w1],
        kind,
        flags,
    })
}

/// Decodes a whole program: CF instructions from index 0 until the one
/// with END_OF_PROGRAM, then each clause they start.
pub fn decode(words: &[u32]) -> Result<Program, Error> {
    decode_until(words, false)
}

/// Decodes a fetch shader: a subroutine that `CALL_FS` runs, ending at its
/// `RETURN` (GX2's fetch shaders carry no END_OF_PROGRAM).
pub fn decode_fetch_shader(words: &[u32]) -> Result<Program, Error> {
    decode_until(words, true)
}

fn decode_until(words: &[u32], at_return: bool) -> Result<Program, Error> {
    let mut cf = Vec::new();
    let mut i = 0u32;
    loop {
        let (w0, w1) = slot(words, i)?;
        let mut c = decode_cf(i, w0, w1)?;
        match &mut c.kind {
            CfKind::Alu {
                addr,
                count,
                clause,
                ..
            } => {
                *clause = decode_alu_clause(words, *addr, *count)?;
            }
            CfKind::Fetch {
                inst,
                addr,
                count,
                fetches,
                ..
            } => {
                // ADDR is in 64-bit units; fetches are 128 bits (§10.3, §10.4).
                for k in 0..*count {
                    let b = 2 * *addr as usize + 4 * k as usize;
                    let w = words.get(b..b + 4).ok_or_else(|| Error {
                        at: 4 * b,
                        what: "fetch clause past the program".into(),
                    })?;
                    fetches.push(decode_fetch([w[0], w[1], w[2], w[3]], *inst == 1));
                }
            }
            _ => {}
        }
        let end =
            c.flags.end_of_program || at_return && matches!(c.kind, CfKind::Plain { inst: 20, .. });
        cf.push(c);
        if end {
            break;
        }
        i += 1;
        if i as usize * 2 >= words.len() {
            return Err(Error {
                at: 8 * i as usize,
                what: "no END_OF_PROGRAM".into(),
            });
        }
    }
    if !at_return {
        decode_subroutines(words, &mut cf)?;
    }
    Ok(Program { cf })
}

/// Subroutines placed after the instruction with END_OF_PROGRAM (§3.7.6):
/// CF instructions are decoded on from there through the RETURN that
/// ends the last subroutine a CALL names.
fn decode_subroutines(words: &[u32], cf: &mut Vec<Cf>) -> Result<(), Error> {
    let target = |cf: &[Cf]| {
        cf.iter()
            .filter_map(|c| match c.kind {
                CfKind::Plain { inst: 18, addr, .. } => Some(addr),
                _ => None,
            })
            .max()
    };
    while let Some(t) = target(cf) {
        if (t as usize) < cf.len() {
            // Done once every target's RETURN is decoded.
            let returned = cf[t as usize..]
                .iter()
                .any(|c| matches!(c.kind, CfKind::Plain { inst: 20, .. }));
            if returned {
                return Ok(());
            }
        }
        let i = cf.len() as u32;
        let (w0, w1) = slot(words, i)?;
        let mut c = decode_cf(i, w0, w1)?;
        if let CfKind::Alu {
            addr,
            count,
            clause,
            ..
        } = &mut c.kind
        {
            *clause = decode_alu_clause(words, *addr, *count)?;
        }
        cf.push(c);
    }
    Ok(())
}
