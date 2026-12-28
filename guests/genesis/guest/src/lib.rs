//! Ahead-of-time Genesis code for the cartridge and recovered Z80 uploads.

mod frontend;
pub mod m68k;
mod z80;

use std::collections::BTreeMap;

use relift_emit::{Alternatives, Function, Insn, Options, Output};
use relift_genesis_analyze::{Code, Config, analyze, z80_resume_code, z80_upload_code};
use relift_ir::Block;
use sha2::{Digest, Sha256};

use frontend::{Bus, devices};

/// Separate translation units because each CPU defines its own context ABI.
#[derive(Debug)]
pub struct Lifted {
    pub units: Vec<Unit>,
    /// Defines `md_program`, which installs both tables in the machine config.
    pub program_c: String,
}

#[derive(Debug)]
pub struct Unit {
    pub dir: String,
    pub output: Output,
    /// Discovered instructions, excluding generated interrupt and fault blocks.
    pub instructions: usize,
}

type Blocks = BTreeMap<u64, (Block, u64)>;

fn emit_unit(
    bus: &Bus<'_>,
    name: &str,
    blocks: &Blocks,
    image_id: [u8; 32],
    versions: BTreeMap<u64, Alternatives>,
    variants: &BTreeMap<u64, Blocks>,
) -> Result<Output, String> {
    emit_units(bus, name, blocks, image_id, false, versions, variants)
}

fn emit_unit_with_guard(
    bus: &Bus<'_>,
    name: &str,
    blocks: &Blocks,
    image_id: [u8; 32],
    entry_guard: bool,
) -> Result<Output, String> {
    emit_units(
        bus,
        name,
        blocks,
        image_id,
        entry_guard,
        BTreeMap::new(),
        &BTreeMap::new(),
    )
}

fn emit_units(
    bus: &Bus<'_>,
    name: &str,
    blocks: &Blocks,
    image_id: [u8; 32],
    entry_guard: bool,
    alternatives: BTreeMap<u64, Alternatives>,
    variants: &BTreeMap<u64, Blocks>,
) -> Result<Output, String> {
    let functions: Vec<_> = blocks
        .iter()
        .map(|(&entry, (block, raw))| Function {
            entry,
            name: format!("{name}_{entry:x}"),
            guest_name: None,
            span: u64::from(block.len.max(1)),
            insts: std::iter::once((entry, (block, raw)))
                .chain(
                    variants
                        .get(&entry)
                        .into_iter()
                        .flatten()
                        .map(|(&key, (b, r))| (key, (b, r))),
                )
                .map(|(key, (block, raw))| (key, Insn::Lifted { block, raw: *raw }))
                .collect(),
            tables: BTreeMap::new(),
            pads: Default::default(),
            guesses: BTreeMap::new(),
            entries: BTreeMap::new(),
        })
        .collect();
    let opts = Options {
        unit_name: name.into(),
        unit_symbol: format!("rl_unit_{name}"),
        io_map: devices(),
        image_id,
        regs_in_context: true,
        entry_guard,
        alternatives,
        ..Options::default()
    };
    let output = relift_emit::emit(bus, &functions, &[], &opts);
    if output.undefined != 0 {
        return Err(format!(
            "{name}: {} undefined instructions",
            output.undefined
        ));
    }
    Ok(output)
}

/// Discover and lift one normalized cartridge. Indirect targets not proved
/// by discovery are left to the runtime's named dispatch miss.
///
/// # Errors
/// A missing reset instruction, ambiguous opcode masks, or a block that cannot be emitted.
pub fn lift(rom: &[u8]) -> Result<Lifted, String> {
    let reset = rom.get(4..8).ok_or("missing reset vector")?;
    let pc = u32::from_be_bytes(reset.try_into().unwrap()) & 0xff_ffff;
    let report = analyze(rom, Config::default());
    if !report.m68k.instructions.contains_key(&pc) {
        return Err(format!("missing 68000 reset instruction at {pc:#x}"));
    }
    let code: BTreeMap<_, _> = report
        .m68k
        .instructions
        .iter()
        .map(|(&addr, &len)| {
            let start = addr as usize;
            (addr, rom[start..start + usize::from(len)].to_vec())
        })
        .collect();
    let image_id = Sha256::digest(rom).into();
    let main = Unit {
        dir: "main".into(),
        instructions: code.len(),
        output: m68k::emit(
            &code,
            "md_main",
            &["md_main.h"],
            ("md_main_read", "md_main_write"),
            image_id,
        )?,
    };
    let images = report.images.iter().map(|i| (i.bytes.as_slice(), &i.code));
    Ok(Lifted {
        units: vec![main, z80::unit(images, image_id)?],
        program_c: PROGRAM.into(),
    })
}

/// Lift known Z80 release snapshots, or return no unit without proved reset code.
///
/// # Errors
/// A snapshot is not 8 KiB, opcode masks are ambiguous, or the lift failed.
pub fn lift_z80_uploads<'a>(
    uploads: impl IntoIterator<Item = (&'a [u8], &'a [bool])>,
    image_id: [u8; 32],
) -> Result<Option<Unit>, String> {
    lift_z80_sequence(
        uploads.into_iter().map(|(bytes, mask)| Z80Upload {
            bytes,
            mask,
            resume_from: None,
        }),
        image_id,
    )
}

/// An observed Z80 release image and, for a bus resume, its prior image in this replay.
pub struct Z80Upload<'a> {
    pub bytes: &'a [u8],
    pub mask: &'a [bool],
    pub resume_from: Option<usize>,
}

/// Lift one sequence of release images, without joining unrelated replay runs.
///
/// # Errors
/// An image or mask is not 8 KiB, a resume index does not precede its image, or emission fails.
pub fn lift_z80_sequence<'a>(
    uploads: impl IntoIterator<Item = Z80Upload<'a>>,
    image_id: [u8; 32],
) -> Result<Option<Unit>, String> {
    let mut images: Vec<(&[u8], Code)> = Vec::new();
    for Z80Upload {
        bytes,
        mask,
        resume_from,
    } in uploads
    {
        let bytes = bytes.try_into().map_err(|_| "Z80 upload must be 8 KiB")?;
        let mask = mask
            .try_into()
            .map_err(|_| "Z80 upload mask must be 8 KiB")?;
        let config = Config::default();
        let code = match resume_from {
            Some(index) => {
                let (_, previous) = images
                    .get(index)
                    .ok_or("Z80 resume must follow its prior image")?;
                z80_resume_code(bytes, mask, previous, config)
            }
            None => z80_upload_code(bytes, mask, config),
        };
        images.push((bytes, code));
    }
    if !images
        .iter()
        .any(|(_, code)| code.instructions.contains_key(&0))
    {
        return Ok(None);
    }
    z80::unit(images.iter().map(|(b, code)| (*b, code)), image_id).map(Some)
}

const PROGRAM: &str = r#"#include "machine.h"
extern const rl_unit rl_unit_md_main, rl_unit_md_z80;
static const rl_unit *const main_units[] = { &rl_unit_md_main };
static const rl_unit *const z80_units[] = { &rl_unit_md_z80 };
void md_program(md_machine_config *config)
{
    config->main_units = main_units;
    config->main_count = 1;
    config->z80_units = z80_units;
    config->z80_count = 1;
}
"#;
