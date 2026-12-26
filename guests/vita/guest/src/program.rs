//! A Vita module's code lifted into one C unit.
//!
//! Every function `relift-vita-analyze` found is lifted from the module's
//! relocated code segments with [`Vita::lift_at`], Thumb instructions in
//! address order so each takes the IT state the one before it leaves. Each
//! import stub becomes a function of two blocks ([`import_blocks`]): the
//! runtime call by library and function NID, then the return. An
//! instruction that does not lift is emitted as a call that stops the
//! program with a report; code discovery did not find is never interpreted.

use std::collections::{BTreeMap, BTreeSet};
use std::fmt::Write as _;

use relift_emit::{Function, Insn, Options, Output};
use relift_guest::LiftFailure;
use relift_ir::Block;
use relift_vita_analyze::{Analysis, EdgeKind, Loc, Module, Unresolved};

use crate::frontend::{Import, Vita, import_blocks, memory_map, raw};

/// An instruction that did not lift.
#[derive(Clone, Debug)]
pub struct Unlifted {
    /// Where.
    pub at: Loc,
    /// Why.
    pub failure: LiftFailure,
}

/// A module lifted to C.
#[derive(Clone, Debug)]
pub struct Lifted {
    /// The directory of its C files and the stem of its symbols.
    pub dir: String,
    /// The C symbol of its `rl_unit`.
    pub symbol: String,
    /// The emitted files.
    pub output: Output,
    /// The functions: entry (bit 0 set in Thumb state) and host name.
    pub functions: Vec<(u32, String)>,
    /// The imports, in trap index order.
    pub imports: Vec<Import>,
    /// Instructions lifted.
    pub instructions: usize,
    /// Instructions that did not lift.
    pub unlifted: Vec<Unlifted>,
    /// The computed transfers discovery left unresolved: each stops the
    /// program with a report when it is reached with a target no lifted
    /// function has.
    pub unresolved: Vec<Unresolved>,
}

/// The host name of the function at `l`.
#[must_use]
pub fn host_name(l: Loc) -> String {
    format!("vita_{}_{:08x}", if l.thumb { 't' } else { 'a' }, l.addr)
}

/// The host name of the import stub at `addr`.
#[must_use]
pub fn import_name(i: &Import) -> String {
    format!("vita_import_{:08x}_{:08x}", i.library_nid, i.nid)
}

type Blocks = BTreeMap<u64, (Result<Block, LiftFailure>, u64)>;

struct Lifting {
    entry: Loc,
    name: String,
    blocks: Blocks,
    tables: BTreeMap<u64, Vec<u64>>,
    span: u64,
}

fn seg_of(m: &Module, addr: u32) -> Option<(&[u8], u32)> {
    m.segments
        .iter()
        .find(|s| s.exec && addr.wrapping_sub(s.base) < s.bytes.len() as u32)
        .map(|s| (s.bytes.as_slice(), s.base))
}

/// Lifts every function `analysis` found in `module`, and its import
/// stubs; `image_id` identifies the module to the runtime.
#[must_use]
pub fn lift(module: &Module, analysis: &Analysis, image_id: [u8; 32]) -> Lifted {
    let report = &analysis.report;
    let calls: BTreeSet<u32> = report
        .functions
        .values()
        .flat_map(|f| f.linked.iter().map(|l| l.addr))
        .collect();
    let imports: Vec<Import> = module
        .stubs
        .values()
        .map(|s| Import {
            addr: s.addr,
            library_nid: s.library_nid,
            nid: s.nid,
        })
        .collect();
    let fe = Vita::with(calls, imports.clone());
    let mut unlifted = Vec::new();
    let mut seen = BTreeSet::new();
    let mut fns: Vec<Lifting> = Vec::new();
    for (entry, f) in &report.functions {
        if f.instructions.is_empty() || entry.copy.is_some() || module.stub_at(entry.addr).is_some()
        {
            continue;
        }
        let mut blocks: Blocks = BTreeMap::new();
        let mut it_at: BTreeMap<u32, u8> = BTreeMap::new();
        let mut end = entry.addr;
        for &l in f.instructions.keys() {
            let pc = u64::from(l.addr);
            if blocks.contains_key(&pc) {
                continue;
            }
            let it = if l.thumb {
                it_at.get(&l.addr).copied().unwrap_or(0)
            } else {
                0
            };
            let lifted = match seg_of(module, l.addr) {
                Some((bytes, base)) => fe.lift_at(bytes, base, l.addr, l.thumb, it).map(|x| {
                    if x.it_next != 0 {
                        it_at.insert(l.addr + x.len, x.it_next);
                    }
                    end = end.max(l.addr + x.len);
                    x.block
                }),
                None => Err(LiftFailure {
                    insn: 0,
                    message: format!("{:#010x} is outside the code", l.addr),
                }),
            };
            if let Err(e) = &lifted
                && seen.insert(l)
            {
                unlifted.push(Unlifted {
                    at: l,
                    failure: e.clone(),
                });
            }
            seen.insert(l);
            let r = seg_of(module, l.addr).map_or(0, |(b, base)| raw(b, base, l.addr, l.thumb));
            blocks.insert(pc, (lifted, r));
        }
        let mut tables: BTreeMap<u64, Vec<u64>> = BTreeMap::new();
        for t in &f.tables {
            tables
                .entry(u64::from(t.site.addr))
                .or_default()
                .extend(t.targets.iter().map(|x| u64::from(x.addr)));
        }
        for e in &f.edges {
            if matches!(e.kind, EdgeKind::Tail | EdgeKind::Pointer) {
                tables
                    .entry(u64::from(e.site.addr))
                    .or_default()
                    .push(u64::from(e.target.addr));
            }
        }
        for v in tables.values_mut() {
            v.sort_unstable();
            v.dedup();
        }
        fns.push(Lifting {
            entry: *entry,
            name: host_name(*entry),
            blocks,
            tables,
            span: u64::from(end - entry.addr),
        });
    }
    for i in &imports {
        let Some(code) = fe.import_trap(i.addr) else {
            continue;
        };
        let blocks: Blocks = import_blocks(i.addr, code)
            .into_iter()
            .map(|(a, b)| (u64::from(a), (Ok(b), 0)))
            .collect();
        fns.push(Lifting {
            entry: Loc::rom(i.addr, false),
            name: import_name(i),
            blocks,
            tables: BTreeMap::new(),
            span: 8,
        });
    }
    fns.sort_by_key(|l| (l.entry.addr, l.entry.thumb));
    let emitted: Vec<Function<'_>> = fns
        .iter()
        .map(|l| Function {
            entry: u64::from(l.entry.addr),
            name: l.name.clone(),
            guest_name: None,
            span: l.span,
            insts: l
                .blocks
                .iter()
                .map(|(pc, (b, raw))| {
                    let i = match b {
                        Ok(block) => Insn::Lifted { block, raw: *raw },
                        Err(e) => Insn::Failed(e),
                    };
                    (*pc, i)
                })
                .collect(),
            tables: l.tables.clone(),
            guesses: BTreeMap::new(),
            pads: BTreeSet::new(),
            entries: BTreeMap::new(),
        })
        .collect();
    let code: Vec<u8> = module
        .segments
        .iter()
        .filter(|s| s.exec)
        .flat_map(|s| s.bytes.iter().copied())
        .collect();
    let hash = sha256_hex(&code);
    let dir = format!("module_{}", &hash[..12]);
    let symbol = format!("rl_unit_vita_{dir}");
    let opts = Options {
        unit_name: dir.clone(),
        unit_symbol: symbol.clone(),
        io_map: memory_map(),
        image_id,
        ..Options::default()
    };
    let output = relift_emit::emit(&fe, &emitted, &[], &opts);
    Lifted {
        dir,
        symbol,
        output,
        functions: fns
            .iter()
            .map(|l| (l.entry.addr | u32::from(l.entry.thumb), l.name.clone()))
            .collect(),
        imports,
        instructions: seen.len(),
        unlifted,
        unresolved: analysis.report.unresolved.clone(),
    }
}

/// The SHA-256 of `bytes` in lowercase hex.
#[must_use]
pub fn sha256_hex(bytes: &[u8]) -> String {
    use sha2::Digest;
    sha2::Sha256::digest(bytes)
        .iter()
        .map(|b| format!("{b:02x}"))
        .collect()
}

/// A loadable segment at its run address, as `program.c` maps it.
#[derive(Clone, Debug)]
pub struct Segment {
    /// The run address.
    pub addr: u32,
    /// The size in memory.
    pub size: u32,
    /// The bytes it starts with.
    pub bytes: Vec<u8>,
    /// Whether it holds code.
    pub exec: bool,
}

/// The module's segments at their run addresses.
#[must_use]
pub fn segments(module: &Module) -> Vec<Segment> {
    module
        .segments
        .iter()
        .map(|s| Segment {
            addr: s.base,
            size: s.memsz.max(s.bytes.len() as u32),
            bytes: s.bytes.clone(),
            exec: s.exec,
        })
        .collect()
}

/// The file name of segment `k`'s bytes under the build's `c/` directory.
#[must_use]
pub fn segment_file(k: usize) -> String {
    format!("seg{k}.bin")
}

/// `data.c`, which embeds each segment's bytes (`seg<k>.bin`,
/// [`segment_file`]).
#[must_use]
pub fn data_c(segs: &[Segment]) -> String {
    let mut s = String::new();
    for (k, g) in segs.iter().enumerate() {
        let symbol = format!("rl_vita_seg{k}");
        if g.bytes.is_empty() {
            let _ = writeln!(
                s,
                "#include <stdint.h>\nextern const uint8_t {symbol}[];\nconst uint8_t {symbol}[1] = {{0}};"
            );
        } else {
            s.push_str(&relift_guest::blob::blob_c(
                &symbol,
                &format!("c/{}", segment_file(k)),
                &g.bytes,
            ));
        }
    }
    s
}

/// `module_start`'s run address with bit 0 set in Thumb state, or 0 when
/// the module has none.
#[must_use]
pub fn module_start(module: &Module) -> u32 {
    let off = module.tables.info.module_start;
    match module.segments.first() {
        Some(text) if off != u32::MAX => text.base.wrapping_add(off),
        _ => 0,
    }
}

/// The names of an import for the runtime's stop report: library NID,
/// function NID, library name and function name.
pub type ImportName = (u32, u32, Option<String>, Option<String>);

fn c_string(s: &str) -> String {
    let mut out = String::from("\"");
    for ch in s.chars() {
        match ch {
            '"' | '\\' => {
                out.push('\\');
                out.push(ch);
            }
            ' '..='~' => out.push(ch),
            _ => {
                let mut b = [0u8; 4];
                for byte in ch.encode_utf8(&mut b).bytes() {
                    let _ = write!(out, "\\{byte:03o}");
                }
            }
        }
    }
    out.push('"');
    out
}

fn c_opt(s: Option<&str>) -> String {
    s.map_or_else(|| "NULL".to_owned(), c_string)
}

/// `program.c`: the module's description for `rl_vita_main` and `main`,
/// with `app_dir`, the host folder `app0:` reads.
#[must_use]
pub fn program_c(
    title: &str,
    lifted: &Lifted,
    segs: &[Segment],
    start: u32,
    names: &[ImportName],
    app_dir: Option<&str>,
) -> String {
    let mut s = String::from(
        "#include <stddef.h>\n#include <stdint.h>\n#include <string.h>\n#include <relift/finish.h>\n#include \"vitamain.h\"\n",
    );
    let _ = writeln!(
        s,
        "extern const rl_unit {0};\nstatic const rl_unit *const units[] = {{ &{0} }};",
        lifted.symbol
    );
    for k in 0..segs.len() {
        let _ = writeln!(s, "extern const uint8_t rl_vita_seg{k}[];");
    }
    s.push_str("static const rl_vita_segment segs[] = {\n");
    for (k, g) in segs.iter().enumerate() {
        let _ = writeln!(
            s,
            "    {{ {:#x}u, {:#x}u, rl_vita_seg{k}, {:#x}u, {}u }},",
            g.addr,
            g.size,
            g.bytes.len(),
            u32::from(g.exec)
        );
    }
    if segs.is_empty() {
        s.push_str("    { 0u, 0u, NULL, 0u, 0u },\n");
    }
    s.push_str("};\nstatic const rl_vita_import_name imports[] = {\n");
    for (lib, nid, ln, fname) in names {
        let _ = writeln!(
            s,
            "    {{ {lib:#010x}u, {nid:#010x}u, {}, {} }},",
            c_opt(ln.as_deref()),
            c_opt(fname.as_deref())
        );
    }
    if names.is_empty() {
        s.push_str("    { 0u, 0u, NULL, NULL },\n");
    }
    let _ = write!(
        s,
        "}};\nstatic const rl_vita_program prog = {{ {}, units, 1u, segs, {}u, {start:#x}u, imports, {}u, {} }};\n\
         extern int relift_info_main(void);\n\
         int main(int argc, char **argv)\n{{\n    if (argc > 1 && strcmp(argv[1], \"--relift-info\") == 0)\n        return rl_finish_main(relift_info_main());\n    return rl_finish_main(rl_vita_main(&prog, argc, argv));\n}}\n",
        c_string(title),
        segs.len(),
        names.len(),
        c_opt(app_dir),
    );
    s
}
