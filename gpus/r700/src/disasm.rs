//! A text form of decoded programs in the spelling of the GX2 shader
//! assembler listings (`.vsh`/`.psh` files as wut's samples carry them):
//!
//! ```text
//! 00 CALL_FS NO_BARRIER
//! 01 ALU: ADDR(32) CNT(16)
//!     0  x: MUL    ____, R1.w, C3.x
//!        y: MUL    ____, R1.w, C3.y
//! 02 EXP_DONE: POS0, R1.xyzw
//! END_OF_PROGRAM
//! ```
//!
//! CF lines carry their CF index in two digits; `NO_BARRIER` marks a clear
//! BARRIER bit. ALU groups are numbered through the program, as AMD's
//! listings number them; `PV<n>` and `PS<n>` name group n's results. A
//! cleared write mask prints `____`.

use crate::decode::{
    AluInst, Cf, CfKind, Cond, Export, Fetch, Program, Slot, Src, TexFetch, VtxFetch,
};
use crate::isa::{self, sel};
use std::fmt::Write;

const CHAN: [char; 4] = ['x', 'y', 'z', 'w'];
/// Destination and export selects (§10.1 SEL_*, §10.3 DST_SEL_*).
const SEL: [char; 8] = ['x', 'y', 'z', 'w', '0', '1', '?', '_'];

fn sel_str(s: &[u32]) -> String {
    s.iter().map(|&v| SEL[v as usize]).collect()
}

fn src(s: &Src, group: u32, literals: &[u32], kc: &[(u32, u32); 2]) -> String {
    let c = CHAN[s.chan as usize];
    let base = match s.sel {
        0..=sel::GPR_LAST => format!("R{}.{c}", s.sel),
        128..=159 => {
            let k = s.sel - sel::KCACHE0;
            format!("KC0[{}].{c}", kc[0].1 * 16 + k)
        }
        160..=191 => {
            let k = s.sel - sel::KCACHE1;
            format!("KC1[{}].{c}", kc[1].1 * 16 + k)
        }
        sel::ZERO => "0.0f".into(),
        sel::ONE => "1.0f".into(),
        sel::ONE_INT => "1".into(),
        sel::M_ONE_INT => "-1".into(),
        sel::HALF => "0.5f".into(),
        sel::ONE_DBL_L => "1.0L".into(),
        sel::ONE_DBL_M => "1.0M".into(),
        sel::HALF_DBL_L => "0.5L".into(),
        sel::HALF_DBL_M => "0.5M".into(),
        sel::LITERAL => {
            let v = literals.get(s.chan as usize).copied().unwrap_or(0);
            format!("(0x{v:08X}, {:e}f).{c}", f32::from_bits(v))
        }
        sel::PV => format!("PV{}.{c}", group.wrapping_sub(1)),
        sel::PS => format!("PS{}", group.wrapping_sub(1)),
        256..=511 => format!("C{}.{c}", s.sel - sel::CFILE),
        v => format!("SEL{v}"),
    };
    let base = if s.rel {
        // Relative addressing: [AR.x], [AL] (§4.6.1).
        format!("{base}[rel]")
    } else {
        base
    };
    let base = if s.abs { format!("|{base}|") } else { base };
    if s.neg { format!("-{base}") } else { base }
}

fn alu_line(slot: Slot, i: &AluInst, group: u32, literals: &[u32], kc: &[(u32, u32); 2]) -> String {
    let mut s = String::new();
    let dst = if i.write_mask {
        format!("R{}.{}", i.dst_gpr, CHAN[i.dst_elem as usize])
    } else {
        "____".into()
    };
    let dst = if i.dst_rel {
        format!("{dst}[rel]")
    } else {
        dst
    };
    let _ = write!(s, "{}: {:<6} {dst}", slot.letter(), i.op.name);
    for x in i.src.iter().take(i.op.srcs as usize) {
        let _ = write!(s, ", {}", src(x, group, literals, kc));
    }
    match i.omod {
        1 => s.push_str(" OMOD_M2"),
        2 => s.push_str(" OMOD_M4"),
        3 => s.push_str(" OMOD_D2"),
        _ => {}
    }
    if i.clamp {
        s.push_str(" CLAMP");
    }
    if i.bank_swizzle != 0 {
        let name = if slot == Slot::T {
            [
                "SCL_210", "SCL_122", "SCL_212", "SCL_221", "SCL_?", "SCL_?", "?", "?",
            ]
        } else {
            [
                "VEC_012", "VEC_021", "VEC_120", "VEC_102", "VEC_201", "VEC_210", "?", "?",
            ]
        };
        let _ = write!(s, " {}", name[i.bank_swizzle as usize]);
    }
    match i.pred_sel {
        2 => s.push_str(" PRED_SEL_ZERO"),
        3 => s.push_str(" PRED_SEL_ONE"),
        _ => {}
    }
    if i.update_exec_mask {
        s.push_str(" UPDATE_EXEC_MASK");
    }
    if i.update_pred {
        s.push_str(" UPDATE_PRED");
    }
    s
}

fn vtx_line(f: &VtxFetch) -> String {
    let name = isa::VTX_INST[f.inst as usize].unwrap_or("VTX_RESERVED");
    let dst = if f.inst == 1 {
        format!("SEM{}", f.semantic_id)
    } else {
        format!("R{}", f.dst_gpr)
    };
    let mut s = format!(
        "{name} {dst}.{}, R{}.{}, b{}",
        sel_str(&f.dst_sel),
        f.src_gpr,
        CHAN[f.src_sel_x as usize],
        f.buffer_id
    );
    if f.offset != 0 {
        let _ = write!(s, " OFFSET({})", f.offset);
    }
    if !f.use_const_fields {
        let _ = write!(
            s,
            " FMT_{} {}{}",
            isa::DATA_FORMAT[f.data_format as usize],
            ["NORM", "INT", "SCALED", "NUM3"][f.num_format_all as usize],
            if f.format_comp_all { " SIGNED" } else { "" }
        );
    }
    if f.endian_swap != 0 {
        let _ = write!(
            s,
            " ENDIAN({})",
            ["NONE", "8IN16", "8IN32", "3"][f.endian_swap as usize]
        );
    }
    if f.mega_fetch {
        let _ = write!(s, " MEGA({})", f.mega_fetch_count + 1);
    } else {
        let _ = write!(s, " MINI({})", f.mega_fetch_count + 1);
    }
    s
}

fn tex_line(f: &TexFetch) -> String {
    let name = isa::TEX_INST[f.inst as usize].unwrap_or("TEX_RESERVED");
    let mut s = format!(
        "{name} R{}.{}, R{}.{}, t{}, s{}",
        f.dst_gpr,
        sel_str(&f.dst_sel),
        f.src_gpr,
        sel_str(&f.src_sel),
        f.resource_id,
        f.sampler_id
    );
    if f.offset != [0; 3] {
        let _ = write!(
            s,
            " OFFSET({}, {}, {})",
            f.offset[0], f.offset[1], f.offset[2]
        );
    }
    if f.lod_bias != 0 {
        let _ = write!(s, " LOD_BIAS({})", f.lod_bias as f32 / 16.0);
    }
    let unnorm: String = f
        .coord_type
        .iter()
        .zip(CHAN)
        .filter(|(n, _)| !**n)
        .map(|(_, c)| c)
        .collect();
    if !unnorm.is_empty() {
        let _ = write!(s, " UNNORM({unnorm})");
    }
    s
}

fn export_target(e: &Export) -> String {
    match (e.inst, e.ty) {
        (39 | 40, 0) => format!("PIX{}", e.array_base),
        (39 | 40, 1) => format!("POS{}", e.array_base - isa::POS_BASE),
        (39 | 40, 2) => format!("PARAM{}", e.array_base),
        _ => format!("MEM(base {}, type {})", e.array_base, e.ty),
    }
}

fn flags(c: &Cf, s: &mut String) {
    if c.flags.whole_quad_mode {
        s.push_str(" WHOLE_QUAD");
    }
    if c.flags.valid_pixel_mode {
        s.push_str(" VALID_PIX");
    }
    if !c.flags.barrier {
        s.push_str(" NO_BARRIER");
    }
}

/// The program's listing, one line per CF instruction, clause line and ALU
/// slot, ending with `END_OF_PROGRAM`.
pub fn listing(p: &Program) -> String {
    let mut out = String::new();
    let mut group = 0u32;
    for c in &p.cf {
        let mut s = format!("{:02} {}", c.index, c.name());
        match &c.kind {
            CfKind::Plain {
                inst,
                addr,
                pop_count,
                cf_const,
                cond,
                ..
            } => {
                // Branch-loop instructions name their target (§3.7).
                if matches!(*inst, 4..=10 | 11..=13 | 15 | 17 | 18 | 24) {
                    let _ = write!(s, " ADDR({addr})");
                }
                if *pop_count != 0 {
                    let _ = write!(s, " POP_CNT({pop_count})");
                }
                match cond {
                    Cond::Active => {}
                    Cond::False => s.push_str(" COND(FALSE)"),
                    Cond::Bool => {
                        let _ = write!(s, " COND(BOOL) CF_CONST({cf_const})");
                    }
                    Cond::NotBool => {
                        let _ = write!(s, " COND(NOT_BOOL) CF_CONST({cf_const})");
                    }
                }
                flags(c, &mut s);
                out.push_str(&s);
                out.push('\n');
            }
            CfKind::Export(e) => {
                s.push(':');
                let burst = if e.burst_count != 0 {
                    format!("-{}", e.burst_count + 1)
                } else {
                    String::new()
                };
                let _ = write!(
                    s,
                    " {}{burst}, R{}.{}",
                    export_target(e),
                    e.rw_gpr,
                    sel_str(&e.swizzle)
                );
                flags(c, &mut s);
                out.push_str(&s);
                out.push('\n');
            }
            CfKind::Fetch {
                addr,
                count,
                fetches,
                ..
            } => {
                let _ = write!(s, ": ADDR({addr}) CNT({count})");
                flags(c, &mut s);
                out.push_str(&s);
                out.push('\n');
                for (k, f) in fetches.iter().enumerate() {
                    let l = match f {
                        Fetch::Vtx { f, .. } => vtx_line(f),
                        Fetch::Tex { f, .. } => tex_line(f),
                    };
                    let _ = writeln!(out, "    {:>4} {l}", 2 * addr + 2 * k as u32);
                }
            }
            CfKind::Alu {
                addr,
                count,
                kcache,
                clause,
                ..
            } => {
                let _ = write!(s, ": ADDR({addr}) CNT({count})");
                for (k, kc) in kcache.iter().enumerate() {
                    if kc.mode != 0 {
                        let _ = write!(
                            s,
                            " KCACHE{k}(CB{}:{}-{})",
                            kc.bank,
                            kc.addr * 16,
                            kc.addr * 16 + if kc.mode == 1 { 15 } else { 31 }
                        );
                    }
                }
                flags(c, &mut s);
                out.push_str(&s);
                out.push('\n');
                let kc = [
                    (kcache[0].bank, kcache[0].addr),
                    (kcache[1].bank, kcache[1].addr),
                ];
                for g in &clause.groups {
                    for (k, (slot, i)) in g.insts.iter().enumerate() {
                        let head = if k == 0 {
                            format!("{group:>5}  ")
                        } else {
                            " ".repeat(7)
                        };
                        let _ =
                            writeln!(out, "{head}{}", alu_line(*slot, i, group, &g.literals, &kc));
                    }
                    group += 1;
                }
            }
        }
    }
    if p.cf.last().is_some_and(|c| c.flags.end_of_program) {
        out.push_str("END_OF_PROGRAM\n");
    }
    out
}
