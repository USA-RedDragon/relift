//! A DOL lifted into one C unit for the runtime's GameCube program
//! (`runtime/guests/gc/run`): the DOL's sections as a module, discovery from
//! its entry with the Gekko frontend, the code its start-up writes to the
//! exception vectors (found by the boot trace, [`crate::trace`]) as a second
//! module lifted at its destination, and the C emitter with the GameCube
//! address map.

use std::collections::BTreeMap;

use relift_analyze::Insn;
use relift_emit::{Options, Output};
use relift_gc_formats::dol::{self, Dol};
use relift_guest::{Frontend, Module, Root, RootKind, Section, SectionKind};

use crate::frontend::{Gekko, io_map};

/// The C symbol of the unit table the emitter writes.
pub const UNIT_SYMBOL: &str = "rl_gc_unit";

/// A lifted DOL.
pub struct Lifted {
    /// The emitter's files: the prelude, the shards and the unit table,
    /// plus `traced.c`, the traced regions for `rl_gc_program`
    /// (`rl_gc_traced`, `rl_gc_traced_count`).
    pub output: Output,
    /// The code the boot trace found, by physical address, lifted at its
    /// destination.
    pub traced: BTreeMap<u32, Vec<u8>>,
    /// Why the boot trace failed, when it did: then nothing written at run
    /// time is lifted ahead, and such code stops as missed code (or is
    /// captured by a dev run, `docs/abi.md` section 6.1).
    pub trace_failure: Option<String>,
    /// The functions discovery found.
    pub functions: usize,
    /// The instructions that did not lift (each runs `rl_undefined`), by
    /// address, with the lifter's reason.
    pub failures: Vec<(u64, String)>,
}

/// The DOL in `file` as a module: its sections at their addresses, the
/// gaps between them zero, and its entry as the one root.
///
/// # Errors
///
/// The file is not a DOL.
pub fn module(file: &[u8]) -> Result<Module, dol::Error> {
    let d = Dol::parse(file)?;
    let base = d.sections.iter().map(|s| s.addr).min().unwrap_or(d.entry);
    let end = d
        .sections
        .iter()
        .map(|s| s.addr + s.size)
        .max()
        .unwrap_or(base);
    let mut image = vec![0u8; (end - base) as usize];
    let mut sections = Vec::new();
    for s in &d.sections {
        let at = (s.addr - base) as usize;
        image[at..at + s.size as usize].copy_from_slice(d.bytes(file, s));
        sections.push(Section {
            addr: u64::from(s.addr),
            size: u64::from(s.size),
            kind: if s.text {
                SectionKind::Code
            } else {
                SectionKind::Data
            },
        });
    }
    let mut roots = vec![Root {
        addr: u64::from(d.entry),
        kind: RootKind::Entry,
        name: None,
    }];
    roots.extend(data_pointers(u64::from(base), &image, &sections));
    Ok(Module {
        name: "dol".into(),
        base: u64::from(base),
        image,
        sections,
        roots,
        pads: Vec::new(),
    })
}

/// The traced code as a module: each run of bytes a section at its
/// physical address, the gaps zero, and every exception vector whose first
/// word was written a root.
pub fn traced_module(code: &BTreeMap<u32, Vec<u8>>) -> Option<Module> {
    let base = *code.keys().next()?;
    let (&last, bytes) = code.iter().next_back()?;
    let end = last + bytes.len() as u32;
    let mut image = vec![0u8; (end - base) as usize];
    let mut sections = Vec::new();
    let mut roots = Vec::new();
    for (&a, b) in code {
        image[(a - base) as usize..][..b.len()].copy_from_slice(b);
        sections.push(Section {
            addr: u64::from(a),
            size: b.len() as u64,
            kind: SectionKind::Code,
        });
        let first = a.next_multiple_of(0x100);
        for v in (first..a + b.len() as u32).step_by(0x100) {
            if (0x100..0x1800).contains(&v) && v + 4 <= a + b.len() as u32 {
                roots.push(Root {
                    addr: u64::from(v),
                    kind: RootKind::Entry,
                    name: Some(format!("vector_{v:04x}")),
                });
            }
        }
    }
    Some(Module {
        name: "vectors".into(),
        base: u64::from(base),
        image,
        sections,
        roots,
        pads: Vec::new(),
    })
}

fn word(m: &Module, pc: u64) -> u64 {
    m.bytes_at(pc).and_then(|b| b.get(..4)).map_or(0, |w| {
        u64::from(u32::from_be_bytes([w[0], w[1], w[2], w[3]]))
    })
}

/// `m` with the roots of code the analysis does not reach from the entry:
/// a root at every DOL code address whose physical alias (the
/// address with translation off, `addr & 0x3FFFFFFF`) appears as a
/// constant in the lifted code, to a fixed point: code entered with
/// translation off, as libogc's `PPCEarlyInit` enters `PPCEarlyInitImpl`
/// by an `rfi` to `0x33C0`, is reached only through such a constant. The
/// runtime runs a physical entry with the lifted code of its cached alias.
/// A constant that only looks like such an address adds a function at a
/// code address, which costs size and nothing else. Then a root at the
/// start of every run of text no function covers (see the loop).
pub fn with_physical_roots(fe: &Gekko, mut m: Module) -> Module {
    use std::collections::BTreeSet;
    let code: Vec<(u64, u64)> = m
        .sections
        .iter()
        .filter(|s| s.kind == SectionKind::Code)
        .map(|s| (s.addr, s.addr + s.size))
        .collect();
    let in_code = |a: u64| code.iter().any(|&(lo, hi)| a >= lo && a < hi);
    let mut have: BTreeSet<u64> = m.roots.iter().map(|r| r.addr).collect();
    loop {
        let a = relift_analyze::discover(fe, &m);
        let mut added = false;
        for f in a.functions.values() {
            for i in f.insts.values() {
                let Insn::Lifted(b) = i else { continue };
                for inst in &b.insts {
                    let relift_ir::Op::Const(k) = &inst.op else {
                        continue;
                    };
                    let Ok(k) = u64::try_from(k.get()) else {
                        continue;
                    };
                    if k == 0 || k >= u64::from(crate::boot::MEM1_SIZE as u32) || k % 4 != 0 {
                        continue;
                    }
                    let alias = 0x8000_0000 | k;
                    if in_code(alias) && lifts(m.base, &m.image, alias) && have.insert(alias) {
                        m.roots.push(Root {
                            addr: alias,
                            kind: RootKind::Entry,
                            name: None,
                        });
                        added = true;
                    }
                }
            }
        }
        // Code no transfer the analysis follows reaches: a jump table whose
        // base the code spills to the stack (newlib's `_vfprintf_r` keeps it
        // at 692(r1) across the format loop), so its targets are found
        // nowhere. A DOL's text sections hold code, so the first word of
        // each run of words no function covers is a root when it lifts.
        // A run that is data kept in text and happens to lift becomes a
        // function nothing enters, which costs size only.
        // A text-gap root whose code reaches a word that does not lift was
        // data after all (libogc's argv block after `__app_start`: "_arg"
        // lifts, the zero word after it does not): drop it for good.
        let before = m.roots.len();
        m.roots.retain(|r| {
            r.kind != RootKind::Hint
                || a.functions
                    .get(&r.addr)
                    .is_none_or(|f| f.insts.values().all(|i| matches!(i, Insn::Lifted(_))))
        });
        added |= m.roots.len() != before;
        let mut covered: BTreeSet<u64> = BTreeSet::new();
        for f in a.functions.values() {
            for (&pc, i) in &f.insts {
                if let Insn::Lifted(b) = i {
                    covered.extend((pc..pc + u64::from(b.len)).step_by(4));
                } else {
                    covered.insert(pc);
                }
            }
        }
        for &(lo, hi) in &code {
            let mut pc = lo;
            while pc + 4 <= hi {
                if covered.contains(&pc) {
                    pc += 4;
                    continue;
                }
                if lifts(m.base, &m.image, pc) && have.insert(pc) {
                    m.roots.push(Root {
                        addr: pc,
                        kind: RootKind::Hint,
                        name: None,
                    });
                    added = true;
                }
                // Skip the rest of this uncovered run: the root's function
                // covers what follows, the next round sees what it does not.
                while pc + 4 <= hi && !covered.contains(&pc) {
                    pc += 4;
                }
            }
        }
        if !added {
            return m;
        }
    }
}

/// The C file of the traced regions.
fn traced_c(code: &BTreeMap<u32, Vec<u8>>) -> String {
    let mut s = String::from("#include \"gcmain.h\"\n");
    for (i, (_, b)) in code.iter().enumerate() {
        s.push_str(&format!("static const uint8_t traced_{i}[] = {{"));
        for x in b {
            s.push_str(&format!("{x},"));
        }
        s.push_str("};\n");
    }
    s.push_str(&format!(
        "const rl_gc_code_region rl_gc_traced[{}] = {{",
        code.len().max(1)
    ));
    for (i, (a, b)) in code.iter().enumerate() {
        s.push_str(&format!("{{{a:#x}u, {}u, traced_{i}}},", b.len()));
    }
    if code.is_empty() {
        s.push_str("{0u, 0u, 0}");
    }
    s.push_str(&format!(
        "}};\nconst uint32_t rl_gc_traced_count = {}u;\n",
        code.len()
    ));
    s
}

/// Whether the word at `a` lifts as an instruction: a pointer that lands on
/// data kept in a text section (libogc's argv block after `__app_start`'s
/// branch) is no code address.
fn lifts(base: u64, image: &[u8], a: u64) -> bool {
    let at = (a - base) as usize;
    image
        .get(at..at + 4)
        .is_some_and(|w| Gekko::default().lift(w, a).is_ok())
}

/// The code addresses stored in the DOL's data sections, as roots: a DOL
/// has no relocations, so every aligned word of a data section that is a
/// 4-aligned address inside a text section counts (constructor and
/// destructor tables, callback tables, vtables). A word that only looks
/// like one adds a function at a code address, which costs size only.
fn data_pointers(base: u64, image: &[u8], sections: &[Section]) -> Vec<Root> {
    let code: Vec<(u64, u64)> = sections
        .iter()
        .filter(|s| s.kind == SectionKind::Code)
        .map(|s| (s.addr, s.addr + s.size))
        .collect();
    let mut seen = std::collections::BTreeSet::new();
    for s in sections.iter().filter(|s| s.kind == SectionKind::Data) {
        let from = (s.addr - base) as usize;
        let bytes = &image[from..from + s.size as usize];
        for w in bytes.as_chunks::<4>().0 {
            let a = u64::from(u32::from_be_bytes(*w));
            if a % 4 == 0 && code.iter().any(|&(lo, hi)| a >= lo && a < hi) && lifts(base, image, a)
            {
                seen.insert(a);
            }
        }
    }
    seen.into_iter()
        .map(|addr| Root {
            addr,
            kind: RootKind::Pointer,
            name: None,
        })
        .collect()
}

/// Lifts the DOL in `file` into one C unit named `rl_gc_unit`, with the
/// code its start-up writes to the vectors (when the boot trace reaches its
/// stop) lifted at its destination in the same unit.
///
/// # Errors
///
/// The file is not a DOL.
pub fn lift(file: &[u8]) -> Result<Lifted, dol::Error> {
    let m = module(file)?;
    let fe = Gekko::default();
    let (traced, trace_failure) = match crate::trace::trace(file) {
        Ok(b) => (b.code, None),
        Err(e) => (BTreeMap::new(), Some(e.to_string())),
    };
    let vm = traced_module(&traced);
    let m = with_physical_roots(&fe, m);
    let mut analyses = vec![(&m, relift_analyze::discover(&fe, &m))];
    if let Some(v) = &vm {
        analyses.push((v, relift_analyze::discover(&fe, v)));
    }
    let mut functions: Vec<relift_emit::Function<'_>> = analyses
        .iter()
        .flat_map(|(m, a)| a.functions.values().map(move |f| (*m, f)))
        .map(|(m, f)| relift_emit::Function {
            entry: f.entry,
            name: format!("gc_{:08x}", f.entry),
            guest_name: f.name.clone(),
            span: f.span(4),
            insts: f
                .insts
                .iter()
                .map(|(&pc, i)| {
                    let e = match i {
                        Insn::Lifted(b) => relift_emit::Insn::Lifted {
                            block: b,
                            raw: word(m, pc),
                        },
                        Insn::Failed(e) => relift_emit::Insn::Failed(e),
                    };
                    (pc, e)
                })
                .collect(),
            tables: f.tables.clone(),
            pads: f.pads.clone(),
            guesses: BTreeMap::new(),
            entries: BTreeMap::new(),
        })
        .collect();
    // The unit's function map is sorted by guest address: the vectors
    // (physical 0x100 up) come before the DOL (0x80000000 up).
    functions.sort_by_key(|f| f.entry);
    let opts = Options {
        unit_name: "dol".into(),
        unit_symbol: UNIT_SYMBOL.into(),
        module_base: m.base,
        io_map: io_map(),
        // rfi returns to SRR0, any instruction (an interrupted one, or a
        // label the program set), so every instruction is an entry, as on
        // the N64: still lifted code, never interpreted.
        enter_anywhere: Some(u64::MAX),
        entry_ranges: true,
        ..Options::default()
    };
    let mut output = relift_emit::emit(&fe, &functions, &[], &opts);
    output.files.push(relift_emit::File {
        name: "traced.c".into(),
        text: traced_c(&traced),
        fns: Vec::new(),
    });
    Ok(Lifted {
        output,
        traced,
        trace_failure,
        functions: functions.len(),
        failures: analyses
            .iter()
            .flat_map(|(_, a)| a.functions.values())
            .flat_map(|f| f.insts.iter())
            .filter_map(|(&pc, i)| match i {
                Insn::Failed(e) => Some((pc, format!("{:#010x}: {}", e.insn, e.message))),
                Insn::Lifted(_) => None,
            })
            .collect(),
    })
}
