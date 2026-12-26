//! A stable text form of decoded Xenos programs, one line per instruction,
//! for golden tests and debugging. The spelling is relift's own: opcode
//! names are the a2xx names of Mesa's tables, fields are written
//! `NAME(value)`, registers `R`, constants `C`, exports by role.
//!
//! - CF: `cf<i>: <OP> <fields>`; an exec is followed by its instructions,
//!   each `  <slot>: ALU ...` or `  <slot>: FETCH ...`.
//! - Swizzles are always four absolute components, write masks four
//!   letters with `_` for an unwritten component.
//! - `(p0)` / `(!p0)` mark a predicated instruction, `[aL]` / `[a0]` a
//!   relative index, `|x|` an absolute value, `SAT` the clamp bit.

use crate::decode::{Program, Slot};
use crate::isa::{
    Alu, Cf, CfOp, Dim, Exec, ExecCond, Export, Fetch, Filter, ScalarArgs, Src, Stage,
    TextureFetch, VertexFetch, swizzle_component,
};
use std::fmt::Write;

const XYZW: [char; 4] = ['x', 'y', 'z', 'w'];

fn mask(m: u32) -> String {
    (0..4)
        .map(|i| if m >> i & 1 != 0 { XYZW[i] } else { '_' })
        .collect()
}

fn pred(predicated: bool, value: bool) -> &'static str {
    match (predicated, value) {
        (false, _) => "",
        (true, true) => " (p0)",
        (true, false) => " (!p0)",
    }
}

/// One CF instruction.
pub fn cf_line(c: &Cf) -> String {
    let mut s = c.op().name().to_string();
    match c {
        Cf::Nop | Cf::MarkVsFetchDone => {}
        Cf::Exec(e) => exec_fields(&mut s, e),
        Cf::LoopStart {
            addr,
            loop_id,
            repeat,
            abs_addr,
        } => {
            let _ = write!(s, " ADDR({addr}) LOOP_ID({loop_id})");
            if *repeat {
                s.push_str(" REPEAT");
            }
            if *abs_addr {
                s.push_str(" ABS");
            }
        }
        Cf::LoopEnd {
            addr,
            loop_id,
            pred_break,
            value,
            abs_addr,
        } => {
            let _ = write!(s, " ADDR({addr}) LOOP_ID({loop_id})");
            if *pred_break {
                s.push_str(" PRED_BREAK");
            }
            if *pred_break || *value {
                let _ = write!(s, " COND({})", u32::from(*value));
            }
            if *abs_addr {
                s.push_str(" ABS");
            }
        }
        Cf::CondCall {
            addr,
            branch,
            abs_addr,
        }
        | Cf::CondJmp {
            addr,
            branch,
            abs_addr,
            ..
        } => {
            let _ = write!(s, " ADDR({addr})");
            if branch.unconditional {
                s.push_str(" ALWAYS");
            }
            if branch.predicated {
                s.push_str(" PRED");
            }
            if !(branch.unconditional || branch.predicated) || branch.bool_index != 0 {
                let _ = write!(s, " BOOL({})", branch.bool_index);
            }
            let _ = write!(s, " COND({})", u32::from(branch.value));
            if let Cf::CondJmp {
                direction: true, ..
            } = c
            {
                s.push_str(" DIR(1)");
            }
            if *abs_addr {
                s.push_str(" ABS");
            }
        }
        Cf::Return { abs_addr } => {
            if *abs_addr {
                s.push_str(" ABS");
            }
        }
        Cf::Alloc {
            kind,
            size,
            no_serial,
            alloc_mode,
        } => {
            let _ = write!(s, " {} SIZE({size})", kind.name());
            if *no_serial {
                s.push_str(" NO_SERIAL");
            }
            if *alloc_mode {
                s.push_str(" ALLOC_MODE");
            }
        }
    }
    s
}

fn exec_fields(s: &mut String, e: &Exec) {
    let _ = write!(s, " ADDR({}) CNT({}) SEQ(", e.addr, e.count);
    for i in 0..e.count {
        s.push(if e.is_fetch(i) { 'F' } else { 'A' });
        if e.is_serialized(i) {
            s.push('!');
        }
    }
    s.push(')');
    match e.cond {
        ExecCond::Always => {}
        ExecCond::Bool { index, value } => {
            let _ = write!(s, " BOOL({index}) COND({})", u32::from(value));
        }
        ExecCond::Pred { value } => {
            let _ = write!(s, " PRED COND({})", u32::from(value));
        }
    }
    let implied = matches!(e.op, CfOp::CondExecPredClean | CfOp::CondExecPredCleanEnd);
    if e.pred_clean && !implied {
        s.push_str(" CLEAN");
    }
    if e.is_yield {
        s.push_str(" YIELD");
    }
    if e.vc != 0 {
        let _ = write!(s, " VC({:#x})", e.vc);
    }
    if e.abs_addr {
        s.push_str(" ABS");
    }
}

fn rel_name(a0: bool) -> &'static str {
    if a0 { "[a0]" } else { "[aL]" }
}

fn src_text(a: &Alu, i: usize, comps: Option<&[u32]>) -> String {
    let s: &Src = &a.src[i];
    let (name, abs) = if s.temp {
        let rel = if s.temp_relative() { "[aL]" } else { "" };
        (format!("R{}{rel}", s.temp_index()), s.temp_abs())
    } else {
        let rel = if a.const_relative(i) {
            rel_name(a.const_a0)
        } else {
            ""
        };
        (format!("C{}{rel}", s.reg), a.abs_constants)
    };
    let sw: String = match comps {
        Some(c) => c.iter().map(|&k| XYZW[k as usize]).collect(),
        None => (0..4).map(|k| XYZW[s.component(k) as usize]).collect(),
    };
    let body = format!("{name}.{sw}");
    let body = if abs { format!("|{body}|") } else { body };
    if s.negate { format!("-{body}") } else { body }
}

fn dest_text(stage: Stage, reg: u32, rel: bool, m: u32, export: bool) -> String {
    let name = if export {
        Export::from_reg(stage, reg).map_or_else(|| format!("export{reg}"), |e| e.name())
    } else if rel {
        format!("R{reg}[aL]")
    } else {
        format!("R{reg}")
    };
    format!("{name}.{}", mask(m))
}

/// One ALU instruction of a `stage` program.
pub fn alu_line(a: &Alu, stage: Stage) -> String {
    let mut s = format!("ALU{}", pred(a.predicated, a.pred_value));
    let vd = dest_text(
        stage,
        a.vector_dest,
        a.vector_dest_rel,
        a.vector_write(),
        a.export,
    );
    let _ = write!(s, " {} {vd} =", a.vector_op.name());
    let srcs: Vec<String> = (0..a.vector_op.sources())
        .map(|i| src_text(a, i, None))
        .collect();
    let _ = write!(s, " {}", srcs.join(", "));
    if a.vector_clamp {
        s.push_str(" SAT");
    }
    let (sreg, srel) = if a.export {
        (a.vector_dest, false)
    } else {
        (a.scalar_dest, a.scalar_dest_rel)
    };
    let sd = dest_text(stage, sreg, srel, a.scalar_write(), a.export);
    let _ = write!(s, " | {} {sd} =", a.scalar_op.name());
    match a.scalar_op.args() {
        ScalarArgs::None => {}
        ScalarArgs::A | ScalarArgs::AB => {
            let _ = write!(s, " {}", src_text(a, 2, None));
        }
        ScalarArgs::ConstTemp => {
            let c = src_text(a, 2, Some(&[a.src[2].component(3)]));
            let b = swizzle_component(a.src[2].swizzle, 0);
            let t = format!("R{}.{}", a.scalar_const_temp(), XYZW[b as usize]);
            let t = if a.src[2].negate { format!("-{t}") } else { t };
            let _ = write!(s, " {c}, {t}");
        }
    }
    if a.scalar_clamp {
        s.push_str(" SAT");
    }
    if a.export {
        if a.export_one() != 0 {
            let _ = write!(s, " ONE({})", mask(a.export_one()));
        }
        if a.export_zero() != 0 {
            let _ = write!(s, " ZERO({})", mask(a.export_zero()));
        }
        if a.scalar_dest != 0 {
            let _ = write!(s, " SDEST({})", a.scalar_dest);
        }
    }
    s
}

fn fetch_dst(reg: u32, rel: bool, sel: &[crate::isa::DstSel; 4]) -> String {
    let r = if rel { "[aL]" } else { "" };
    let sw: String = sel.iter().map(|d| d.letter()).collect();
    format!("R{reg}{r}.{sw}")
}

fn vfetch_line(v: &VertexFetch) -> String {
    let mut s = format!("FETCH{} VFETCH", pred(v.predicated, v.pred_value));
    let r = if v.src_rel { "[aL]" } else { "" };
    let _ = write!(
        s,
        " {} = R{}{r}.{} VF({}) {} {} {} STRIDE({})",
        fetch_dst(v.dst, v.dst_rel, &v.dst_sel),
        v.src,
        XYZW[v.src_comp as usize],
        v.constant,
        v.format.name(),
        if v.signed { "SIGNED" } else { "UNSIGNED" },
        if v.unnormalized { "INT" } else { "NORM" },
        v.stride
    );
    if v.offset != 0 {
        let _ = write!(s, " OFFSET({})", v.offset);
    }
    if v.index_rounded {
        s.push_str(" ROUND");
    }
    if v.mini {
        s.push_str(" MINI");
    }
    if v.prefetch != 0 {
        let _ = write!(s, " PREFETCH({})", v.prefetch);
    }
    if v.exp_adjust != 0 {
        let _ = write!(s, " EXP_ADJUST({})", v.exp_adjust);
    }
    if v.signed_rf_no_zero {
        s.push_str(" RF_NO_ZERO");
    }
    s
}

fn tfetch_line(t: &TextureFetch) -> String {
    let mut s = format!(
        "FETCH{} {}.{}",
        pred(t.predicated, t.pred_value),
        t.op.name(),
        t.dim.name()
    );
    let r = if t.src_rel { "[aL]" } else { "" };
    let n = match t.dim {
        Dim::D1 => 1,
        Dim::D2 => 2,
        _ => 3,
    };
    let sw: String = t.src_comp.iter().map(|&k| XYZW[k as usize]).collect();
    let _ = write!(
        s,
        " {} = R{}{r}.{} TF({})",
        fetch_dst(t.dst, t.dst_rel, &t.dst_sel),
        t.src,
        sw,
        t.constant
    );
    if n < 3 {
        let _ = write!(s, " COORDS({n})");
    }
    if t.fetch_valid_only {
        s.push_str(" VALID_ONLY");
    }
    if t.unnormalized {
        s.push_str(" UNNORM");
    }
    for (name, f) in [
        ("MAG", t.mag),
        ("MIN", t.min),
        ("MIP", t.mip),
        ("VOL_MAG", t.vol_mag),
        ("VOL_MIN", t.vol_min),
    ] {
        if f != Filter::FromConst {
            let _ = write!(s, " {name}({})", f.name());
        }
    }
    if t.aniso != 7 {
        let _ = write!(s, " ANISO({})", t.aniso);
    }
    if t.arbitrary != 7 {
        let _ = write!(s, " ARBITRARY({})", t.arbitrary);
    }
    if !t.use_comp_lod {
        s.push_str(" NO_COMP_LOD");
    }
    if t.use_reg_lod {
        s.push_str(" REG_LOD");
    }
    if t.use_reg_gradients {
        s.push_str(" REG_GRADIENTS");
    }
    s.push_str(if t.center { " CENTER" } else { " CENTROID" });
    if t.lod_bias != 0 {
        let _ = write!(s, " LOD_BIAS({}/16)", t.lod_bias);
    }
    if t.offset != [0; 3] {
        let _ = write!(
            s,
            " OFFSET({}/2,{}/2,{}/2)",
            t.offset[0], t.offset[1], t.offset[2]
        );
    }
    s
}

/// One fetch instruction.
pub fn fetch_line(f: &Fetch) -> String {
    match f {
        Fetch::Vertex(v) => vfetch_line(v),
        Fetch::Texture(t) => tfetch_line(t),
    }
}

/// The whole program: every CF instruction, each exec followed by its
/// instructions.
pub fn listing(p: &Program) -> String {
    let mut s = String::new();
    for (i, c) in p.cf.iter().enumerate() {
        let _ = writeln!(s, "cf{i}: {}", cf_line(c));
        let Cf::Exec(e) = c else { continue };
        for k in 0..e.count {
            let slot = (e.addr + k) as usize;
            let line = match &p.slots[slot] {
                Slot::Alu(a) => alu_line(a, p.stage),
                Slot::Fetch(f) => fetch_line(f),
                _ => continue,
            };
            let _ = writeln!(s, "  {slot}: {line}");
        }
    }
    s
}
