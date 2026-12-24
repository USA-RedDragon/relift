//! Listings in picasso's spelling (devkitPro picasso's `Manual.md` and
//! its assembler's operand syntax).
//!
//! [`line`] gives one instruction with flow targets as word addresses
//! (`@12`); [`source`] gives a whole SHBIN as a picasso source file, with
//! procedures, labels and `.else`/`.end` blocks rebuilt from the flow
//! instructions, which `picasso -n` assembles back to the same program
//! words (operand descriptors may be numbered differently).

use crate::decode::{Inst, Kind, Operand, Program, reads};
use crate::isa::{Cond, CondOp, Desc, Dst, Index, Op, Src};
use crate::shbin::{Constant, Dvle, GshMode, Shbin, Stage};
use std::collections::BTreeMap;
use std::fmt::Write;

const COMP: [char; 4] = ['x', 'y', 'z', 'w'];

fn reg(r: Src) -> String {
    match r {
        Src::Input(n) => format!("v{n}"),
        Src::Temp(n) => format!("r{n}"),
        Src::Const(n) => format!("c{n}"),
    }
}

fn dst_reg(d: Dst) -> String {
    match d {
        Dst::Output(n) => format!("o{n}"),
        Dst::Temp(n) => format!("r{n}"),
    }
}

/// A swizzle with the components `used` keeps; the others take a used
/// neighbour's selector so the shortest picasso spelling (a short mask
/// repeats its last component) can be printed.
fn swizzle(sel: [usize; 4], used: [bool; 4]) -> String {
    let mut s = sel;
    let first = (0..4).find(|&c| used[c]);
    let Some(first) = first else {
        return String::new();
    };
    if (0..4).all(|c| !used[c] || s[c] == c) {
        return String::new();
    }
    let mut last = s[first];
    for c in 0..4 {
        if used[c] {
            last = s[c];
        } else {
            s[c] = last;
        }
    }
    let mut n = 4;
    while n > 1 && s[n - 1] == s[n - 2] {
        n -= 1;
    }
    if s == [0, 1, 2, 3] {
        return String::new();
    }
    let t: String = s[..n].iter().map(|&c| COMP[c]).collect();
    format!(".{t}")
}

fn mask(m: u32) -> String {
    if m == 0xf {
        return String::new();
    }
    let t: String = (0..4)
        .filter(|c| m >> c & 1 != 0)
        .map(|c| COMP[c])
        .collect();
    format!(".{t}")
}

fn operand(o: Operand, d: Desc, op: Op, m: u32) -> String {
    let used = reads(op, o.slot, m);
    let idx = match o.index {
        Index::None => "",
        Index::A0x => "[a0.x]",
        Index::A0y => "[a0.y]",
        Index::Al => "[aL]",
    };
    format!(
        "{}{}{}{}",
        if d.neg(o.slot) { "-" } else { "" },
        reg(o.reg),
        idx,
        swizzle(d.selectors(o.slot), used)
    )
}

/// picasso's spelling of a format 2 condition.
pub fn cond(c: Cond) -> String {
    let f = |name: &str, r: bool| format!("{}{name}", if r { "" } else { "!" });
    match c.op {
        CondOp::X => f("cmp.x", c.refx),
        CondOp::Y => f("cmp.y", c.refy),
        CondOp::And => format!("{} && {}", f("cmp.x", c.refx), f("cmp.y", c.refy)),
        CondOp::Or => format!("{} || {}", f("cmp.x", c.refx), f("cmp.y", c.refy)),
    }
}

/// The operands of `i` with flow targets spelled by `target(dst, num)`.
fn text(p: &Program, i: &Inst, target: &dyn Fn(u32, u32) -> String) -> String {
    let d = p.desc(i);
    let name = i.opcode.mnemonic;
    match i.kind {
        Kind::Plain => name.to_string(),
        Kind::Arith { dst, src, .. } => {
            let m = d.mask();
            let mut s = format!("{name} {}{}", dst_reg(dst), mask(m));
            for o in src.iter().flatten() {
                s.push_str(", ");
                s.push_str(&operand(*o, d, i.op(), m));
            }
            s
        }
        Kind::Mova { src, .. } => {
            let m = d.mask() & 3;
            let a = match m {
                1 => "a0.x",
                2 => "a0.y",
                _ => "a0.xy",
            };
            format!("{name} {a}, {}", operand(src, d, Op::Mova, m))
        }
        Kind::Cmp { src, x, y, .. } => format!(
            "{name} {}, {}, {}, {}",
            operand(src[0], d, Op::Cmp, 3),
            x.name(),
            y.name(),
            operand(src[1], d, Op::Cmp, 3)
        ),
        Kind::Flow { dst, num, cond: c } => match i.op() {
            Op::Breakc | Op::Ifc => format!("{name} {}", cond(c)),
            Op::Call => format!("{name} {}", target(dst, num)),
            _ => format!("{name} {}, {}", cond(c), target(dst, num)),
        },
        Kind::Bool { dst, num, b } => match i.op() {
            Op::Ifu => format!("{name} b{b}"),
            Op::Jmpu => format!(
                "{name} {}b{b}, {}",
                if num & 1 != 0 { "!" } else { "" },
                target(dst, num)
            ),
            _ => format!("{name} b{b}, {}", target(dst, num)),
        },
        Kind::Loop { i: n, .. } => format!("{name} i{n}"),
        Kind::Setemit { vtx, prim, winding } => {
            let mut s = format!("{name} {vtx}");
            let flags: Vec<&str> = [(prim, "prim"), (winding, "inv")]
                .iter()
                .filter(|f| f.0)
                .map(|f| f.1)
                .collect();
            if !flags.is_empty() {
                s.push_str(", ");
                s.push_str(&flags.join(" "));
            }
            s
        }
    }
}

/// One instruction; flow targets print as `@dst` (and `@dst+num` for
/// calls), IFC/IFU and LOOP with their block bounds after a `;`.
pub fn line(p: &Program, pc: usize) -> String {
    let Some(i) = p.inst(pc) else {
        return format!(
            "; unknown {:08x}",
            p.code.get(pc).copied().unwrap_or_default()
        );
    };
    let t = |dst: u32, num: u32| match i.op() {
        Op::Call | Op::Callc | Op::Callu => format!("@{dst}+{num}"),
        _ => format!("@{dst}"),
    };
    let mut s = text(p, &i, &t);
    match i.kind {
        Kind::Flow { dst, num, .. } | Kind::Bool { dst, num, .. }
            if matches!(i.op(), Op::Ifc | Op::Ifu) =>
        {
            let _ = write!(s, " ; else @{dst}, end @{}", dst + num);
        }
        Kind::Loop { dst, .. } => {
            let _ = write!(s, " ; last @{dst}");
        }
        _ => {}
    }
    s
}

/// The whole program, one numbered [`line`] per word.
pub fn listing(p: &Program) -> String {
    let mut s = String::new();
    for pc in 0..p.code.len() {
        let _ = writeln!(s, "{pc:4}: {}", line(p, pc));
    }
    s
}

/// A failure to express a program as picasso source.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Unspellable(pub String);

impl core::fmt::Display for Unspellable {
    fn fmt(&self, f: &mut core::fmt::Formatter<'_>) -> core::fmt::Result {
        f.write_str(&self.0)
    }
}

impl std::error::Error for Unspellable {}

#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
enum Block {
    Proc,
    For,
    If,
}

#[derive(Clone, Copy, Debug)]
struct Region {
    start: usize,
    end: usize,
    kind: Block,
    else_at: Option<usize>,
}

fn proc_name(main: (usize, usize), r: (usize, usize)) -> String {
    if r == main {
        "main".into()
    } else {
        format!("p{}_{}", r.0, r.1 - r.0)
    }
}

/// A float24 constant component in decimal, exact (picasso rounds the
/// text to the nearest f32 and truncates that to 24 bits).
fn f24_text(bits: u32) -> String {
    let f = f32::from_bits(crate::f24::to_f32(bits));
    if f.is_nan() || f.is_infinite() {
        return format!("{f}");
    }
    let mut s = format!("{f:?}");
    if !s.contains('.') && !s.contains('e') {
        s.push_str(".0");
    }
    s
}

/// The SHBIN's program as picasso source for its single DVLE. Fails for
/// several DVLEs, for blocks that do not nest, and for instructions
/// picasso has no spelling for (CMP's `lg` and `or`, a MOVA writing
/// neither element, unknown opcodes).
pub fn source(sh: &Shbin) -> Result<String, Unspellable> {
    let [dvle] = sh.dvles.as_slice() else {
        return Err(Unspellable(format!("{} DVLEs", sh.dvles.len())));
    };
    let p = &sh.program;
    let insts = p
        .decode_all()
        .map_err(|e| Unspellable(format!("decode: {e}")))?;
    let main = (dvle.main as usize, dvle.endmain as usize);
    let mut procs = vec![main];
    let mut labels: BTreeMap<usize, String> = BTreeMap::new();
    let mut regions = Vec::new();
    for (pc, i) in insts.iter().enumerate() {
        match (i.op(), i.kind) {
            (Op::Call | Op::Callc, Kind::Flow { dst, num, .. })
            | (Op::Callu, Kind::Bool { dst, num, .. }) => {
                let r = (dst as usize, (dst + num) as usize);
                if !procs.contains(&r) {
                    procs.push(r);
                }
            }
            (Op::Jmpc, Kind::Flow { dst, .. }) | (Op::Jmpu, Kind::Bool { dst, .. }) => {
                labels.insert(dst as usize, format!("l{dst}"));
            }
            (Op::Ifc, Kind::Flow { dst, num, .. }) | (Op::Ifu, Kind::Bool { dst, num, .. }) => {
                let (dst, num) = (dst as usize, num as usize);
                if dst <= pc {
                    return Err(Unspellable(format!("IF at {pc} ends at {dst}")));
                }
                regions.push(Region {
                    start: pc,
                    end: dst + num,
                    kind: Block::If,
                    else_at: (num > 0).then_some(dst),
                });
            }
            (Op::Loop, Kind::Loop { dst, .. }) => {
                if (dst as usize) < pc {
                    return Err(Unspellable(format!("LOOP at {pc} ends at {dst}")));
                }
                regions.push(Region {
                    start: pc,
                    end: dst as usize + 1,
                    kind: Block::For,
                    else_at: None,
                });
            }
            (Op::Cmp, Kind::Cmp { x, y, .. }) => {
                for c in [x, y] {
                    if matches!(c, crate::isa::CmpOp::Lg | crate::isa::CmpOp::Or) {
                        return Err(Unspellable(format!("CMP {} at {pc}", c.name())));
                    }
                }
            }
            (Op::Mova, _) if p.desc(i).mask() & 3 == 0 => {
                return Err(Unspellable(format!("MOVA without a0 element at {pc}")));
            }
            _ => {}
        }
    }
    for &(s, e) in &procs {
        regions.push(Region {
            start: s,
            end: e,
            kind: Block::Proc,
            else_at: None,
        });
    }
    regions.sort_by(|a, b| {
        a.start
            .cmp(&b.start)
            .then(b.end.cmp(&a.end))
            .then(a.kind.cmp(&b.kind))
    });
    let mut out = String::new();
    header(&mut out, dvle);
    let mut stack: Vec<Region> = Vec::new();
    let mut next = 0;
    let n = insts.len();
    for pc in 0..=n {
        while let Some(top) = stack.last() {
            if top.end == pc {
                out.push_str(".end\n");
                stack.pop();
            } else if top.end < pc {
                return Err(Unspellable(format!(
                    "block {:?} {}..{} does not nest",
                    top.kind, top.start, top.end
                )));
            } else {
                break;
            }
        }
        if let Some(top) = stack.last()
            && top.else_at == Some(pc)
        {
            out.push_str(".else\n");
        }
        if stack.iter().any(|r| r.else_at == Some(pc) && r.end != pc)
            && stack.last().is_some_and(|t| t.else_at != Some(pc))
        {
            return Err(Unspellable(format!(".else at {pc} does not nest")));
        }
        if pc == n {
            break;
        }
        while next < regions.len() && regions[next].start == pc {
            let r = regions[next];
            if let Some(top) = stack.last()
                && r.end > top.end
            {
                return Err(Unspellable(format!(
                    "block {:?} {}..{} does not nest",
                    r.kind, r.start, r.end
                )));
            }
            if r.kind == Block::Proc {
                let _ = writeln!(out, ".proc {}", proc_name(main, (r.start, r.end)));
                if r.start == r.end {
                    out.push_str(".end\n");
                    next += 1;
                    continue;
                }
            }
            stack.push(r);
            next += 1;
        }
        if stack.is_empty() {
            return Err(Unspellable(format!("instruction {pc} outside a procedure")));
        }
        if let Some(l) = labels.get(&pc) {
            let _ = writeln!(out, "{l}:");
        }
        let Some(i) = insts.get(pc) else {
            break;
        };
        let t = |dst: u32, num: u32| match i.op() {
            Op::Call | Op::Callc | Op::Callu => {
                proc_name(main, (dst as usize, (dst + num) as usize))
            }
            _ => format!("l{dst}"),
        };
        let _ = writeln!(out, "\t{}", text(p, i, &t));
    }
    if let Some(r) = stack.last() {
        return Err(Unspellable(format!(
            "block {:?} {}..{} runs past the program",
            r.kind, r.start, r.end
        )));
    }
    for (&at, l) in &labels {
        if at >= n {
            return Err(Unspellable(format!("label {l} past the program")));
        }
    }
    Ok(out)
}

fn header(out: &mut String, d: &Dvle) {
    if d.stage == Stage::Geometry {
        let _ = match d.gsh_mode {
            GshMode::Point => writeln!(out, ".gsh point c0"),
            GshMode::Variable => writeln!(out, ".gsh variable c0 {}", d.gsh_variable_vtx_num),
            GshMode::Fixed => writeln!(
                out,
                ".gsh fixed c95 c{} {}",
                d.gsh_fixed_vtx_start, d.gsh_fixed_vtx_num
            ),
            GshMode::Other(_) => writeln!(out, ".gsh"),
        };
    }
    for r in 0..16 {
        if d.input_mask >> r & 1 != 0 {
            let _ = writeln!(out, ".in in{r} v{r}");
        }
    }
    for o in &d.outputs {
        if let Some(n) = o.semantic.name() {
            let _ = writeln!(out, ".out - {n} o{}{}", o.reg, mask(u32::from(o.mask)));
        }
    }
    for c in &d.constants {
        let _ = match *c {
            Constant::Float { reg, value } => {
                writeln!(out, ".setf c{reg}({})", value.map(f24_text).join(", "))
            }
            Constant::Int { reg, value } => writeln!(
                out,
                ".seti i{reg}({}, {}, {}, {})",
                value[0], value[1], value[2], value[3]
            ),
            Constant::Bool { reg, value } => writeln!(out, ".setb b{reg} {value}"),
        };
    }
}
