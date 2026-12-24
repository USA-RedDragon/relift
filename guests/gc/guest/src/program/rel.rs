//! Build-time REL translation. Neither opcodes nor register numbers depend
//! on OSLink. Materialize only the operands its relocation streams rewrite.
use super::{Gekko, Lifted, emit, uncovered};
use relift_analyze::Insn;
use relift_gc_formats::rel::{Kind, Rel};
use relift_guest::{Module, Root, RootKind, Section, SectionKind};
use relift_ir::{Block, Inst, Next, Op, Value, Width};
use std::{
    collections::{BTreeMap, BTreeSet},
    sync::Arc,
};

pub(crate) const OPERANDS: [&str; 5] = [
    "gc.rel.pc",
    "gc.rel.hi",
    "gc.rel.lo",
    "gc.rel.u16",
    "gc.rel.branch",
];
pub(crate) fn operand(name: &str, at: &str) -> Option<String> {
    let addr = format!("(RL_GC_REL_BASE + (uint32_t)({at}))");
    let imm = format!("rl_gc_rel_imm(mem, {addr})");
    Some(match name {
        "gc.rel.pc" => addr,
        "gc.rel.hi" => format!("({imm} << 16)"),
        "gc.rel.lo" => format!("(uint64_t)(int64_t)(int16_t){imm}"),
        "gc.rel.u16" => imm,
        "gc.rel.branch" => format!("rl_gc_rel_branch(mem, {addr})"),
        _ => return None,
    })
}

// A nontrivial positive immediate keeps the PPC template from simplifying
// away an add of zero. Only at a recorded D-form site, replace that exact
// constant with the linked operand. Fail if the template no longer uses it.
const FIELD: u32 = 0x5432;
fn relocate(b: &mut Block, word: u32, patched: bool) -> Result<(), &'static str> {
    let op = word >> 26;
    let branch = patched && op == 18;
    let imm = patched && !branch;
    let pc = b.pc;
    let lr = matches!(op, 16..=19);
    if !patched && !lr {
        return Ok(());
    }
    let mut found = false;
    let mut map = Vec::<Value>::new();
    for mut i in std::mem::take(&mut b.insts) {
        let mut replacement = None;
        if let Op::Const(k) = i.op {
            let value = k.get();
            if imm
                && value
                    == u128::from(if matches!(op, 15 | 25 | 27 | 29) {
                        FIELD << 16
                    } else {
                        FIELD
                    })
            {
                replacement = Some((
                    match op {
                        15 | 25 | 27 | 29 => "gc.rel.hi",
                        10 | 24 | 26 | 28 => "gc.rel.u16",
                        _ => "gc.rel.lo",
                    },
                    pc,
                ));
                found = true;
            } else if lr && value == u128::from(pc + 4) {
                replacement = Some(("gc.rel.pc", pc + 4));
            }
        }
        i.op = if let Some((name, n)) = replacement {
            let at = Value(b.insts.len() as u32);
            b.insts.push(Inst {
                op: Op::konst(n.into()),
                width: Some(Width::W64),
            });
            Op::intrinsic(name, vec![at])
        } else {
            i.op.map_values(&|v| map[v.index()])
        };
        map.push(Value(b.insts.len() as u32));
        b.insts.push(i);
    }
    match &mut b.exit.next {
        Next::Dynamic(v) | Next::Select { cond: v, .. } => *v = map[v.index()],
        Next::Const(_) => {}
    }
    if imm && !found {
        return Err("REL operand missing from PPC template");
    }
    if branch {
        // Insert ahead of Tick and Sync: a sync observes the actual target.
        let end = b.insts.split_off(b.insts.len() - 2);
        let at = Value(b.insts.len() as u32);
        b.insts.push(Inst {
            op: Op::konst(pc.into()),
            width: Some(Width::W64),
        });
        b.exit.next = Next::Dynamic(Value(b.insts.len() as u32));
        b.insts.push(Inst {
            op: Op::intrinsic("gc.rel.branch", vec![at]),
            width: Some(Width::W64),
        });
        b.insts.extend(end);
    }
    Ok(())
}

/// Lift a REL at file offsets. The unit is not installed as a static DOL:
/// register its descriptor with the GameCube run layer instead.
///
/// # Errors
/// Invalid REL, unsupported executable relocation or malformed instruction.
pub fn lift_rel(file: &[u8]) -> Result<Lifted, &'static str> {
    lift_profile(file, Gekko::default(), &BTreeMap::new(), &mut |_, _| {})
}

/// Like [`lift_rel`], with the other modules of the disc (`modules`, by id):
/// the code they import from this one is an entry of it too.
pub fn lift_rel_among(
    file: &[u8],
    modules: &BTreeMap<u32, Vec<u8>>,
) -> Result<Lifted, &'static str> {
    lift_profile(file, Gekko::default(), modules, &mut |_, _| {})
}

pub(crate) fn lift_profile(
    file: &[u8],
    mut fe: Gekko,
    modules: &BTreeMap<u32, Vec<u8>>,
    on: &mut dyn FnMut(&str, usize),
) -> Result<Lifted, &'static str> {
    let rel = Rel::parse(file)?;
    let mut image = file.to_vec();
    let mut patches = BTreeSet::new();
    let mut roots = BTreeSet::new();
    roots.extend(
        [rel.prolog, rel.epilog, rel.unresolved]
            .into_iter()
            .flatten(),
    );
    let mut sections = Vec::new();
    for s in &rel.sections {
        if s.offset == 0 || s.size == 0 {
            continue;
        }
        if s.text {
            roots.insert(s.offset);
        }
        sections.push(Section {
            addr: s.offset.into(),
            size: s.size.into(),
            kind: if s.text {
                SectionKind::Code
            } else {
                SectionKind::Data
            },
        });
    }
    // What the other modules import from this one: a function only another
    // module calls may lie past padding no gap seed gets over.
    for (&id, other) in modules {
        if id == rel.id {
            continue;
        }
        let other = Rel::parse(other)?;
        for r in other
            .imports
            .iter()
            .filter(|i| i.id == rel.id)
            .flat_map(|i| &i.patches)
        {
            if let Some(target) = rel.sections.get(r.target as usize)
                && target.text
                && r.addend < target.size
                && r.addend.is_multiple_of(4)
            {
                roots.insert(target.offset + r.addend);
            }
        }
    }
    for imp in &rel.imports {
        for r in &imp.patches {
            if imp.id == rel.id {
                let target = rel.sections[r.target as usize];
                if target.text && r.addend < target.size && r.addend.is_multiple_of(4) {
                    roots.insert(target.offset + r.addend);
                }
            }
            let s = rel.sections[r.section as usize];
            if !s.text {
                continue;
            }
            let dest = s.offset + r.offset;
            let pc = dest & !3;
            let bytes = image
                .get_mut(pc as usize..)
                .and_then(|b| b.get_mut(..4))
                .ok_or("short REL instruction")?;
            let w = u32::from_be_bytes([bytes[0], bytes[1], bytes[2], bytes[3]]);
            let marked = match r.kind {
                Kind::Rel24 if pc == dest && w >> 26 == 18 && w & 2 == 0 => {
                    (w & 0xfc00_0003) | 0x0200_0000
                }
                Kind::Addr16 | Kind::Addr16Hi | Kind::Addr16Ha | Kind::Addr16Lo
                    if dest == pc + 2 && matches!(w>>26,7|8|10..=15|24..=29|32..=55) =>
                {
                    (w & 0xffff_0000) | FIELD
                }
                _ => return Err("unsupported REL text relocation"),
            };
            bytes.copy_from_slice(&marked.to_be_bytes());
            patches.insert(u64::from(pc));
        }
    }
    let id = rel.id;
    let prefix = format!("gc_m{id}");
    let mut m = Module {
        name: format!("rel{id}"),
        base: 0,
        image,
        sections,
        roots: roots
            .into_iter()
            .map(|addr| Root {
                addr: addr.into(),
                kind: RootKind::Pointer,
                name: None,
            })
            .collect(),
        pads: Vec::new(),
        entry_regs: Default::default(),
    };
    fe.relocatable = true;
    let mut analysis = super::discover(&fe, &m, on);
    // A function imported only by another REL need not have a local reference.
    loop {
        let gaps = uncovered(&m, &analysis);
        if gaps.is_empty() {
            break;
        }
        let known = analysis
            .functions
            .iter()
            .map(|(&a, f)| (a, f.kind))
            .collect();
        let seeds = gaps.iter().map(|&(a, _)| a).collect::<Vec<_>>();
        let more = relift_analyze::discover_more(&fe, &m, &known, &seeds);
        if more.functions.is_empty() {
            break;
        }
        on(&m.name, more.functions.len());
        analysis.functions.extend(more.functions);
    }
    for f in analysis.functions.values_mut() {
        for (&pc, i) in &mut f.insts {
            if let Insn::Lifted(b) = i {
                relocate(
                    Arc::make_mut(b),
                    super::word(&m, pc) as u32,
                    patches.contains(&pc),
                )?;
            }
        }
    }
    m.image.copy_from_slice(file);
    let gaps = uncovered(&m, &analysis);
    let mut lifted = emit(
        &fe,
        &[(&m, analysis)],
        &prefix,
        &m.name,
        BTreeMap::new(),
        None,
        gaps,
    );
    for f in &mut lifted.output.files {
        if f.name == relift_emit::PRELUDE_NAME {
            f.text.push_str(&format!(
                "\nextern uint32_t rl_{prefix}_base;\n#define RL_GC_REL_BASE rl_{prefix}_base\n"
            ));
        }
        if f.name == "traced.c" {
            f.text.push_str(&format!("uint32_t rl_{prefix}_base;\n"));
        }
    }
    Ok(lifted)
}
