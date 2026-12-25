//! The areas besides the spec tables that a guest's meter measures: its CPUs'
//! instruction sets and its GPU shader forms, each as the forms that lift
//! of the forms the generated model defines. An area the platform has and
//! no table measures is an area with nothing counted, so it holds the meter
//! down rather than being left out.

use std::collections::BTreeSet;
use std::path::Path;

const MAXWELL: &str = "gpus/sm53/LOWERING.md";

/// What kind of part of the platform an area is; each kind has one colour.
#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord)]
pub enum Kind {
    /// A CPU's instruction set.
    Cpu,
    /// A GPU's commands or shader instructions.
    Gpu,
    /// System calls, services and other operating system surface.
    Os,
    /// Audio hardware: sound chips, DSPs, channels.
    Audio,
    /// Controllers, pads and other input.
    Input,
    /// Hardware modes, commands and timing.
    Hardware,
    /// Device registers, channels and mappers.
    Registers,
    /// File formats and module sections.
    Formats,
}

impl Kind {
    /// Every kind, in meter order.
    pub const ALL: [Kind; 8] = [
        Kind::Cpu,
        Kind::Gpu,
        Kind::Audio,
        Kind::Input,
        Kind::Os,
        Kind::Hardware,
        Kind::Registers,
        Kind::Formats,
    ];

    /// The legend's name for the kind.
    pub fn label(self) -> &'static str {
        match self {
            Kind::Cpu => "CPU instructions",
            Kind::Gpu => "GPU commands and shaders",
            Kind::Audio => "Audio",
            Kind::Input => "Input",
            Kind::Os => "OS calls and services",
            Kind::Hardware => "Hardware modes",
            Kind::Registers => "Registers and devices",
            Kind::Formats => "Formats and loaders",
        }
    }

    /// The kind's colour.
    pub fn color(self) -> &'static str {
        match self {
            Kind::Cpu => "#3b82f6",
            Kind::Gpu => "#c0569b",
            Kind::Audio => "#0ea5e9",
            Kind::Input => "#f97316",
            Kind::Os => "#e0a030",
            Kind::Hardware => "#219e89",
            Kind::Registers => "#8b5cf6",
            Kind::Formats => "#64748b",
        }
    }

    /// The name of the kind in `areas.tsv`.
    pub fn key(self) -> &'static str {
        match self {
            Kind::Cpu => "cpu",
            Kind::Gpu => "gpu",
            Kind::Audio => "audio",
            Kind::Input => "input",
            Kind::Os => "os",
            Kind::Hardware => "hardware",
            Kind::Registers => "registers",
            Kind::Formats => "formats",
        }
    }

    /// The kind of a spec table by its file name.
    pub fn of_table(table: &str) -> Kind {
        match table {
            "gpu" | "gpu-isa" | "isa" => Kind::Gpu,
            "modes" => Kind::Hardware,
            "registers" | "devices" | "sound" | "apu" | "coprocessors" | "mappers" => {
                Kind::Registers
            }
            "formats" | "sections" => Kind::Formats,
            _ => Kind::Os,
        }
    }
}

/// One measured area of a guest: what relift has of what the platform has.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Area {
    /// The kind of area.
    pub kind: Kind,
    /// The area's name.
    pub name: String,
    /// What relift has.
    pub have: usize,
    /// What the platform has; 0 for an area nothing measures yet.
    pub total: usize,
}

impl Area {
    /// The share of the area that relift has, 0 when nothing measures it.
    pub fn fraction(&self) -> f64 {
        if self.total == 0 {
            0.0
        } else {
            self.have as f64 / self.total as f64
        }
    }
}

fn read(root: &Path, path: &str) -> Result<String, String> {
    std::fs::read_to_string(root.join(path)).map_err(|e| format!("{path}: {e}"))
}

fn checked(name: &str, path: &str, have: usize, total: usize) -> Result<Area, String> {
    if total == 0 || have > total {
        Err(format!(
            "{path}: invalid instruction counts {have} of {total}"
        ))
    } else {
        Ok(Area {
            kind: if name.contains("shader") {
                Kind::Gpu
            } else {
                Kind::Cpu
            },
            name: name.to_string(),
            have,
            total,
        })
    }
}

/// The row of `profile` in `cpus/<cpu>/census.tsv`, which the CPU crate's
/// test `census` writes from its generated decode tables and templates.
fn census(root: &Path, cpu: &str, profile: &str, name: &str) -> Result<Area, String> {
    census_at(root, &format!("cpus/{cpu}/census.tsv"), profile, name)
}

fn census_at(root: &Path, path: &str, profile: &str, name: &str) -> Result<Area, String> {
    let path = path.to_string();
    let text = read(root, &path)?;
    for line in text.lines().filter(|l| !l.starts_with('#')) {
        let f: Vec<&str> = line.split('\t').collect();
        if let [p, have, total] = f.as_slice()
            && *p == profile
        {
            let num = |s: &str| {
                s.parse::<usize>()
                    .map_err(|_| format!("{path}: bad count {s:?}"))
            };
            return checked(name, &path, num(have)?, num(total)?);
        }
    }
    Err(format!("{path}: no profile {profile}"))
}

fn x86(root: &Path, path: &str, name: &str) -> Result<Area, String> {
    let text = read(root, path)?;
    let count = text.lines().next().and_then(|line| {
        let line = line
            .strip_prefix("# Opcodes without a template: ")?
            .strip_suffix(" generate.")?;
        let (have, total) = line.split_once(" of ")?;
        Some((have.parse::<usize>().ok()?, total.parse::<usize>().ok()?))
    });
    match count {
        Some((have, total)) => checked(name, path, have, total),
        None => Err(format!("{path}: invalid generated opcode counts")),
    }
}

fn maxwell(root: &Path) -> Result<Area, String> {
    let text = read(root, MAXWELL)?;
    let (_, table) = text
        .split_once("|---|---|---|---|\n")
        .ok_or_else(|| format!("{MAXWELL}: missing table"))?;
    let mut seen = BTreeSet::new();
    let mut translated = 0;
    for row in table.lines().take_while(|line| line.starts_with("| ")) {
        let mut fields = row[2..].split('|').map(str::trim);
        let Some((form, status)) = fields.next().zip(fields.next()) else {
            return Err(format!("{MAXWELL}: malformed form row"));
        };
        if form.is_empty() || !seen.insert(form) {
            return Err(format!("{MAXWELL}: empty or duplicate form {form:?}"));
        }
        match status {
            "exact" | "pseudo" | "exact and pseudo" => translated += 1,
            "stop" => {}
            _ => return Err(format!("{MAXWELL}: unknown status {status:?}")),
        }
    }
    let reasons = refusals(root)?;
    checked(
        "Maxwell shader forms and operand variants",
        MAXWELL,
        translated,
        seen.len() + reasons,
    )
}

const LOWER_SOURCES: [&str; 3] = [
    "gpus/sm53/src/lower/build.rs",
    "gpus/sm53/src/lower/flow.rs",
    "gpus/sm53/src/lower/mod.rs",
];

fn literal_after(text: &str, at: usize) -> Option<String> {
    let rest = text[at..].trim_start();
    let body = rest.strip_prefix('"')?;
    let mut out = String::new();
    let mut chars = body.chars();
    while let Some(c) = chars.next() {
        match c {
            '"' => return Some(out),
            '\\' => out.push(chars.next()?),
            c => out.push(c),
        }
    }
    None
}

/// The number of distinct operand variants the translator refuses: each
/// distinct reason string of a refusal path in the lowering sources.
fn refusals(root: &Path) -> Result<usize, String> {
    let mut seen = BTreeSet::new();
    for path in LOWER_SOURCES {
        let text = read(root, path)?;
        for key in ["Err(", "Stop(", "stop(i,", "reason:", "&str ="] {
            for (at, _) in text.match_indices(key) {
                if let Some(lit) = literal_after(&text, at + key.len()) {
                    seen.insert(lit);
                }
            }
        }
    }
    if seen.is_empty() {
        Err(format!("{}: no refusal paths found", LOWER_SOURCES[0]))
    } else {
        Ok(seen.len())
    }
}

/// The instruction and shader areas of `guest`, besides its spec tables.
/// The GPU command lists of the guests that have one are rows of their spec
/// tables already.
pub(super) fn guest(root: &Path, guest: &str) -> Result<Vec<Area>, String> {
    let c = |cpu: &str, profile: &str, name: &str| census(root, cpu, profile, name);
    Ok(match guest {
        "3ds" => vec![
            c("arm32", "armv6k", "ARMv6K instructions")?,
            census_at(
                root,
                "gpus/pica/census.tsv",
                "pica",
                "PICA200 shader operations",
            )?,
        ],
        "gb" => vec![c("sm83", "sm83", "SM83 opcodes")?],
        "gba" => vec![c("arm32", "armv4t", "ARMv4T instructions")?],
        "gc" => vec![c("ppc", "gekko", "Gekko/Broadway instructions")?],
        "linux" => vec![
            c("arm64", "cortex-a57", "A64 encodings (Cortex-A57)")?,
            c("ppc", "gekko", "PowerPC 750 instructions")?,
            x86(root, "cpus/x86/gen/missing.txt", "x86 opcodes")?,
            x86(root, "cpus/x86/gen/missing64.txt", "x86-64 opcodes")?,
        ],
        "macos" => vec![
            c("arm64", "apple-m2", "A64 encodings (Apple M2)")?,
            x86(root, "cpus/x86/gen/missing64.txt", "x86-64 opcodes")?,
        ],
        "n64" => vec![
            c("mips", "vr4300", "VR4300 instructions")?,
            c("rsp", "rsp", "RSP instructions")?,
        ],
        "nds" => vec![
            c("arm32", "armv5te", "ARMv5TE instructions")?,
            c("arm32", "armv4t", "ARMv4T instructions")?,
        ],
        "ps1" => vec![c("mips", "r3000a", "R3000A and GTE instructions")?],
        "ps2" => vec![c("mips", "r5900", "R5900 instructions")?],
        "ps3" => vec![
            c("ppc", "cell-ppe", "Cell PPE instructions")?,
            c("spu", "spu", "Cell SPU instructions")?,
        ],
        "neogeo" => vec![c("m68k", "m68000", "M68000 instructions")?],
        "ngp" => vec![c("tlcs900h", "tlcs900h", "TLCS-900/H opcodes")?],
        "psp" => vec![c("mips", "allegrex", "Allegrex instructions")?],
        "sms" => vec![c("z80", "z80", "Z80 opcodes")?],
        "switch" => vec![
            c("arm64", "cortex-a57", "A64 encodings (Cortex-A57)")?,
            maxwell(root)?,
        ],
        "wasm" => vec![census_at(
            root,
            "guests/wasm/guest/census.tsv",
            "wasm",
            "WebAssembly operators",
        )?],
        "wiiu" => vec![
            c("ppc", "broadway", "Broadway instructions")?,
            census_at(
                root,
                "gpus/r700/census.tsv",
                "r700",
                "R700 shader instructions",
            )?,
        ],
        "windows" => vec![x86(root, "cpus/x86/gen/missing64.txt", "x86-64 opcodes")?],
        "xbox" => vec![x86(root, "cpus/x86/gen/missing.txt", "x86 opcodes")?],
        _ => Vec::new(),
    })
}
