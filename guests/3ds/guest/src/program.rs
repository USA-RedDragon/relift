//! A 3DS program's code lifted into C units.
//!
//! Every unit `relift-3ds-analyze` reads (the main executable now, its CRO
//! modules later) becomes a C unit of its own, named by its id and the hash
//! of its text. The code set is mapped read-only and executable by the
//! kernel, so a lifted function needs no entry check: the bytes it was
//! lifted from are the bytes the CPU runs. An instruction that does not
//! lift is emitted as a call that stops the program with a report; code
//! discovery did not find is never interpreted.
//!
//! [`program_c`] and [`data_c`] write the program's entry for the runtime's
//! 3DS layer (`runtime/guests/3ds`, `ctrmain.h`): its code set as segments
//! embedded from `seg<k>.bin` files, its lifted units, and the main thread.

use std::collections::{BTreeMap, BTreeSet};
use std::fmt::Write as _;

use relift_3ds_analyze::{EdgeKind, Loc, Program as Units, UnitId, UnitReport};
use relift_3ds_formats::exheader::ExHeader;
use relift_emit::{Function, Insn, Options, Output};
use relift_guest::LiftFailure;
use relift_ir::Block;

use crate::frontend::{Ctr, memory_map, raw};

/// An instruction that did not lift.
#[derive(Clone, Debug)]
pub struct Unlifted {
    /// The unit.
    pub unit: UnitId,
    /// Where.
    pub at: Loc,
    /// Why.
    pub failure: LiftFailure,
}

/// One lifted unit.
#[derive(Clone, Debug)]
pub struct LiftedUnit {
    /// Which unit.
    pub id: UnitId,
    /// The directory of its C files and the stem of its symbols.
    pub dir: String,
    /// The C symbol of its `rl_unit`.
    pub symbol: String,
    /// The emitted files.
    pub output: Output,
    /// The functions: entry (bit 0 set in Thumb state) and host name.
    pub functions: Vec<(u32, String)>,
}

/// Everything a program lifts to.
#[derive(Clone, Debug)]
pub struct Lifted {
    /// The units.
    pub units: Vec<LiftedUnit>,
    /// Instructions lifted.
    pub instructions: usize,
    /// Instructions that did not lift.
    pub unlifted: Vec<Unlifted>,
}

impl Lifted {
    /// Functions in all units.
    #[must_use]
    pub fn functions(&self) -> usize {
        self.units.iter().map(|u| u.functions.len()).sum()
    }
}

/// The host name of the function at `l` in unit `id`.
#[must_use]
pub fn host_name(id: UnitId, l: Loc) -> String {
    format!(
        "ctr_{}_{}_{:08x}",
        id.name(),
        if l.thumb { 't' } else { 'a' },
        l.addr
    )
}

/// The units of a 3DSX file.
///
/// # Errors
///
/// The file does not parse.
pub fn import_3dsx(file: &[u8]) -> Result<Units, relift_3ds_analyze::Error> {
    Units::from_3dsx(file)
}

/// The units of a decrypted CXI (NCCH) file: its extended header and its
/// ExeFS `.code`, decompressed when the header says so.
///
/// # Errors
///
/// The file does not parse, is encrypted, has no extended header or
/// ExeFS, or its `.code` is shorter than the code set.
pub fn import_cxi(file: &[u8]) -> Result<Units, relift_3ds_analyze::Error> {
    let ncch = relift_3ds_formats::Ncch::parse(file)?;
    let exheader = ncch
        .exheader()?
        .ok_or(relift_3ds_formats::Error::Malformed(
            "the NCCH has no extended header (not a CXI)",
        ))?;
    let code = ncch.code()?;
    Units::from_code(&exheader, &code)
}

/// The level 3 RomFS image of a 3DSX (its embedded RomFS) or a CXI, or
/// `None` when the program has none.
///
/// # Errors
///
/// The file does not parse, or its RomFS does not.
pub fn romfs_level3(file: &[u8]) -> Result<Option<&[u8]>, relift_3ds_formats::Error> {
    if file.starts_with(b"3DSX") {
        return relift_3ds_formats::X3dsx::parse(file)?.romfs();
    }
    Ok(relift_3ds_formats::Ncch::parse(file)?
        .romfs()?
        .map(|r| r.level3()))
}

/// The units of an extracted ExeFS `.code` (decompressed or not, as the
/// extended header says) and the extended header's bytes.
///
/// # Errors
///
/// The extended header does not parse, `.code` does not decompress or is
/// shorter than the code set.
pub fn import_exefs(exheader: &[u8], code: &[u8]) -> Result<Units, relift_3ds_analyze::Error> {
    let h = ExHeader::parse(exheader)?;
    let code = if h.system.compress_code {
        relift_3ds_formats::lz::decompress(code)?
    } else {
        code.to_vec()
    };
    Units::from_code(&h, &code)
}

type Blocks = BTreeMap<u64, (Result<Block, LiftFailure>, u64)>;

/// A function to emit: entry, instructions, jump tables and span.
type Lifting = (Loc, Blocks, BTreeMap<u64, Vec<u64>>, u64);

/// Lifts every unit of `units` as `reports` found them; `image_id`
/// identifies the program to the runtime.
#[must_use]
pub fn lift(units: &Units, reports: &[UnitReport], image_id: [u8; 32]) -> Lifted {
    lift_with_dsp_clock(units, reports, image_id, false)
}

/// Like [`lift`], with guest work charged when an ahead-of-time DSP image is active.
#[must_use]
pub fn lift_with_dsp_clock(
    units: &Units,
    reports: &[UnitReport],
    image_id: [u8; 32],
    dsp_clock: bool,
) -> Lifted {
    let mut out = Vec::new();
    let mut unlifted = Vec::new();
    let mut instructions = BTreeSet::new();
    for r in reports {
        let Some(u) = units.units.iter().find(|u| u.id == r.id) else {
            continue;
        };
        let calls: BTreeSet<u32> = r
            .report
            .functions
            .values()
            .flat_map(|f| f.linked.iter().map(|l| l.addr))
            .collect();
        let fe = Ctr::with_calls(calls).with_dsp_clock(dsp_clock);
        let text = &u.text;
        let mut fns: Vec<Lifting> = Vec::new();
        for (entry, f) in &r.report.functions {
            if f.instructions.is_empty() || entry.copy.is_some() {
                continue;
            }
            let mut blocks: Blocks = BTreeMap::new();
            for &l in f.instructions.keys() {
                let pc = u64::from(l.addr);
                if blocks.contains_key(&pc) {
                    continue;
                }
                let lifted = if u.in_text(l.addr) {
                    fe.lift_at(&text.bytes, text.base, l.addr, l.thumb)
                } else {
                    Err(LiftFailure {
                        insn: 0,
                        message: format!("{:#010x} is outside the text", l.addr),
                    })
                };
                let first = instructions.insert((r.id, l));
                if let Err(e) = &lifted
                    && first
                {
                    unlifted.push(Unlifted {
                        unit: r.id,
                        at: l,
                        failure: e.clone(),
                    });
                }
                blocks.insert(pc, (lifted, raw(&text.bytes, text.base, l.addr, l.thumb)));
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
            let span = f
                .instructions
                .keys()
                .map(|l| l.addr + l.size())
                .max()
                .unwrap_or(entry.addr)
                - entry.addr;
            fns.push((*entry, blocks, tables, u64::from(span)));
        }
        let emitted: Vec<Function<'_>> = fns
            .iter()
            .map(|(entry, blocks, tables, span)| Function {
                entry: u64::from(entry.addr),
                name: host_name(r.id, *entry),
                guest_name: None,
                span: *span,
                insts: blocks
                    .iter()
                    .map(|(pc, (b, raw))| {
                        let i = match b {
                            Ok(block) => Insn::Lifted { block, raw: *raw },
                            Err(e) => Insn::Failed(e),
                        };
                        (*pc, i)
                    })
                    .collect(),
                tables: tables.clone(),
                guesses: BTreeMap::new(),
                pads: BTreeSet::new(),
                entries: BTreeMap::new(),
            })
            .collect();
        let hash = sha256_hex(&text.bytes);
        let dir = if dsp_clock {
            format!("{}_{}_dsp_clock", r.id.name(), &hash[..12])
        } else {
            format!("{}_{}", r.id.name(), &hash[..12])
        };
        let symbol = format!("rl_unit_3ds_{dir}");
        let opts = Options {
            unit_name: dir.clone(),
            unit_symbol: symbol.clone(),
            io_map: memory_map(),
            image_id,
            ..Options::default()
        };
        let output = relift_emit::emit(&fe, &emitted, &[], &opts);
        out.push(LiftedUnit {
            id: r.id,
            dir,
            symbol,
            output,
            functions: fns
                .iter()
                .map(|(l, ..)| (l.addr | u32::from(l.thumb), host_name(r.id, *l)))
                .collect(),
        });
    }
    Lifted {
        units: out,
        instructions: instructions.len(),
        unlifted,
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

/// Where a 3DSX's code set is loaded and its main thread starts.
pub const CODE_BASE: u32 = 0x0010_0000;

/// The main thread's priority of a 3DSX (the Homebrew Launcher's) and of a
/// CXI whose extended header names none.
pub const MAIN_PRIORITY: i32 = 0x30;

/// The main thread's stack size of a 3DSX.
pub const STACK_3DSX: u32 = 0x0010_0000;

/// A segment of the code set the runtime maps: guest address, size in
/// memory, the bytes it starts with and its MemPerm bits (1 read, 2 write,
/// 4 execute).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Segment {
    /// Guest address.
    pub addr: u32,
    /// Bytes in memory (the data segment's includes its bss).
    pub size: u32,
    /// The bytes it starts with.
    pub bytes: Vec<u8>,
    /// MemPerm bits.
    pub perm: u32,
}

/// The code set of the first unit of `units` (the executable): text read
/// and execute, rodata read, data with its bss read and write. Empty
/// segments are left out.
#[must_use]
pub fn segments(units: &Units) -> Vec<Segment> {
    let Some(u) = units.units.first() else {
        return Vec::new();
    };
    [(&u.text, 0, 5), (&u.rodata, 0, 1), (&u.data, u.bss, 3)]
        .into_iter()
        .filter(|(s, extra, _)| !s.bytes.is_empty() || *extra != 0)
        .map(|(s, extra, perm)| Segment {
            addr: s.base,
            size: s.bytes.len() as u32 + extra,
            bytes: s.bytes.clone(),
            perm,
        })
        .collect()
}

/// The file name of segment `k`'s bytes under the build's `c/` directory.
#[must_use]
pub fn segment_file(k: usize) -> String {
    format!("seg{k}.bin")
}

/// The symbol of the user's shared font in `font.c`.
pub const FONT_SYMBOL: &str = "rl_3ds_user_font";
/// The file of the user's shared font in the build's `c/`.
pub const FONT_FILE: &str = "font.bin";

/// The shared font a project names (`game.font`), as `program.c` hands it
/// to the runtime: its size, pointer words and header region; the bytes go
/// in [`font_c`].
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct UserFont {
    /// Size of the BCFNT.
    pub size: u32,
    /// Offsets of its pointer words.
    pub pointers: Vec<u32>,
    /// The region word of the shared block's header.
    pub region: u32,
}

/// `font.c`: the user's shared font as [`FONT_SYMBOL`], embedded from
/// [`FONT_FILE`].
#[must_use]
pub fn font_c(bytes: &[u8]) -> String {
    relift_guest::blob::blob_c(FONT_SYMBOL, &format!("c/{FONT_FILE}"), bytes)
}

/// `data.c`, which embeds each segment's bytes (`seg<k>.bin`,
/// [`segment_file`]).
#[must_use]
pub fn data_c(segs: &[Segment]) -> String {
    let mut s = String::new();
    for (k, g) in segs.iter().enumerate() {
        let symbol = format!("rl_3ds_seg{k}");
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

/// Launch identity carried by a decrypted NCCH, not inferred from a host path.
pub struct ProgramIdentity {
    /// Program ID from the NCCH header.
    pub program_id: u64,
    /// The raw, fixed-width product code.
    pub product_code: [u8; 16],
    /// The raw maker code as a little-endian word.
    pub maker_code: u16,
    /// Remaster version from the ExHeader's system information.
    pub remaster_version: u16,
}

/// Model selected by a 3DS project.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Model {
    /// Use the installed profile unless the content requires New hardware.
    Default,
    /// Use Old Nintendo 3DS.
    Old,
    /// Use New Nintendo 3DS.
    New,
}

/// Launch metadata independent of the lifted program ABI.
pub struct Launch {
    /// The project's requested model.
    pub model: Model,
    /// The selected executable declares itself New-exclusive in its SMDH.
    pub new_exclusive: bool,
    /// The selected executable's New memory mode; absent for 3DSX.
    pub new_mode: Option<u8>,
    /// The original input kind, for launch diagnostics.
    pub input_kind: &'static str,
    /// Requested CPU controls in PTM order: fast clock, then L2.
    pub cpu_config: u8,
}

/// `program.c`: the program's description for `rl_3ds_main` and `main`.
/// `entry` is the main thread's entry, `services` the service access list
/// (`None` for any name, as the Homebrew Launcher gives a 3DSX), `romfs`
/// the host file holding the level 3 RomFS image (`None` for none).
#[must_use]
#[allow(clippy::too_many_arguments)]
pub fn program_c(
    (title, project): (&str, &str),
    lifted: &Lifted,
    segs: &[Segment],
    entry: u32,
    stack: u32,
    priority: i32,
    services: Option<&[String]>,
    romfs: Option<&str>,
    font: Option<&UserFont>,
    identity: Option<&ProgramIdentity>,
    launch: Option<&Launch>,
) -> String {
    let mut s = String::from(
        "#include <stddef.h>\n#include <stdint.h>\n#include <string.h>\n#include <relift/finish.h>\n#include \"ctrmain.h\"\n",
    );
    for u in &lifted.units {
        let _ = writeln!(s, "extern const rl_unit {};", u.symbol);
    }
    s.push_str("static const rl_unit *const units[] = {\n");
    for u in &lifted.units {
        let _ = writeln!(s, "    &{},", u.symbol);
    }
    if lifted.units.is_empty() {
        s.push_str("    NULL,\n");
    }
    s.push_str("};\n");
    for k in 0..segs.len() {
        let _ = writeln!(s, "extern const uint8_t rl_3ds_seg{k}[];");
    }
    s.push_str("static const rl_3ds_segment segs[] = {\n");
    for (k, g) in segs.iter().enumerate() {
        let _ = writeln!(
            s,
            "    {{ {:#x}u, {:#x}u, rl_3ds_seg{k}, {:#x}u, {}u }},",
            g.addr,
            g.size,
            g.bytes.len(),
            g.perm
        );
    }
    if segs.is_empty() {
        s.push_str("    { 0u, 0u, NULL, 0u, 0u },\n");
    }
    s.push_str("};\n");
    let list = match services {
        Some(names) => {
            s.push_str("static const char *const services[] = {\n");
            for n in names {
                let _ = writeln!(s, "    {},", c_string(n));
            }
            s.push_str("    NULL,\n};\n");
            format!("services, {}u", names.len())
        }
        None => "NULL, 0u".to_string(),
    };
    let font_ref = match font {
        Some(f) => {
            let _ = writeln!(s, "extern const uint8_t {FONT_SYMBOL}[];");
            s.push_str("static const uint32_t font_pointers[] = {\n");
            for p in &f.pointers {
                let _ = writeln!(s, "    {p:#x}u,");
            }
            if f.pointers.is_empty() {
                s.push_str("    0u,\n");
            }
            let _ = writeln!(
                s,
                "}};\nstatic const rl_3ds_font font = {{ {FONT_SYMBOL}, {:#x}u, font_pointers, {}u, {}u }};",
                f.size,
                f.pointers.len(),
                f.region
            );
            "&font"
        }
        None => "NULL",
    };
    let identity_ref = if let Some(identity) = identity {
        let _ = writeln!(
            s,
            "static const rl_3ds_identity identity = {{ .program_id = UINT64_C(0x{:016x}), .product_code = {{",
            identity.program_id
        );
        for byte in identity.product_code {
            let _ = write!(s, " {byte:#04x}u,");
        }
        let _ = writeln!(
            s,
            " }}, .maker_code = {:#06x}u, .remaster_version = {:#06x}u }};",
            identity.maker_code, identity.remaster_version
        );
        "&identity"
    } else {
        "NULL"
    };
    let call = if let Some(launch) = launch {
        let model = match launch.model {
            Model::Default => "RL_3DS_MODEL_DEFAULT",
            Model::Old => "RL_3DS_MODEL_OLD",
            Model::New => "RL_3DS_MODEL_NEW",
        };
        let _ = writeln!(
            s,
            "static const rl_3ds_launch launch = {{ {model}, {}u, {}u, {}u, {} }};",
            u8::from(launch.new_exclusive),
            launch.new_mode.unwrap_or(u8::MAX),
            launch.cpu_config,
            c_string(launch.input_kind),
        );
        "rl_3ds_main_with_launch(&prog, &launch, argc, argv)"
    } else {
        "rl_3ds_main(&prog, argc, argv)"
    };
    let _ = write!(
        s,
        "extern const rl_3ds_dsp rl_3ds_uploads[];\nstatic const rl_3ds_program prog = {{ {}, {}, units, {}u, segs, {}u, {entry:#x}u, {priority}, {stack:#x}u, {list}, {}, rl_3ds_uploads, {font_ref}, {identity_ref} }};\n\
         extern int relift_info_main(void);\n\
         int main(int argc, char **argv)\n{{\n    if (argc > 1 && strcmp(argv[1], \"--relift-info\") == 0)\n        return rl_finish_main(relift_info_main());\n    return rl_finish_main({call});\n}}\n",
        c_string(title),
        c_string(project),
        lifted.units.len(),
        segs.len(),
        romfs.map_or_else(|| "NULL".to_string(), c_string),
    );
    s
}
