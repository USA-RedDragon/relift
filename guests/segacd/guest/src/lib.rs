//! Static units for both 68000s and any Z80 driver uploaded during Sega CD boot.

use std::collections::BTreeMap;

use relift_emit::Output;
use relift_genesis::{Z80Upload, lift_z80_sequence, m68k};
use relift_segacd_analyze::{
    BIOS_LEN, Code, Config, Moment, Report, Z80Moment, analyze_boot_media,
};
pub use relift_segacd_analyze::{IP_BASE, SP_BASE};
use sha2::{Digest, Sha256};

/// The separately linked CPU units and their discovery evidence.
#[derive(Debug)]
pub struct Bios {
    pub main: Output,
    pub sub: Output,
    pub sub_overlay: Option<SubOverlay>,
    /// Guarded Z80 lift if a release snapshot contains proved reset code.
    pub z80: Option<Output>,
    pub report: Report,
}

/// Instructions whose live PRG-RAM bytes select the Sub CPU lift.
#[derive(Debug)]
pub struct SubOverlay {
    pub output: Output,
    pub guard_end: u32,
    pub resident: BTreeMap<u32, Vec<u8>>,
    pub replacement: BTreeMap<u32, Vec<u8>>,
}

fn code_bytes(
    code: &Code,
    image: &[u8],
    ip: &[u8],
    side: &str,
) -> Result<BTreeMap<u32, Vec<u8>>, String> {
    code.instructions
        .iter()
        .map(|(&pc, &length)| {
            let (image, start) = if pc >= IP_BASE {
                (ip, (pc - IP_BASE) as usize)
            } else {
                (image, pc as usize)
            };
            let bytes = image
                .get(start..start + usize::from(length))
                .ok_or_else(|| {
                    format!("Sega CD {side} BIOS instruction outside image at {pc:#x}")
                })?;
            Ok((pc, bytes.to_vec()))
        })
        .collect()
}

fn check_reset(code: &Code, image: &[u8], side: &str) -> Result<(), String> {
    let vector: [u8; 4] = image
        .get(4..8)
        .and_then(|bytes| bytes.try_into().ok())
        .ok_or_else(|| format!("Sega CD {side} BIOS has no reset vector"))?;
    let pc = u32::from_be_bytes(vector) & 0xff_ffff;
    if !code.instructions.contains_key(&pc) {
        return Err(format!(
            "Sega CD {side} BIOS reset instruction not found at {pc:#x}"
        ));
    }
    Ok(())
}

/// Discover and lift the supplied Sega CD boot ROM in the disc boot map.
/// The sub CPU unit uses the image recovered at release, not a stand-in.
/// At runtime the lifted main CPU must still perform the real upload.
///
/// # Errors
/// Invalid ROM size, missing reset code or sub image, or a lifting failure.
pub fn lift_bios(rom: &[u8]) -> Result<Bios, String> {
    lift_with_sp(rom, &[])
}

/// Lift the BIOS with a system program loaded at $6000 by the sub CPU.
///
/// # Errors
/// Returns an error for invalid boot code or a system program outside PRG RAM.
pub fn lift_with_sp(rom: &[u8], sp: &[u8]) -> Result<Bios, String> {
    lift_programs(rom, &[], 0, sp, 0, (false, None), &|_| None)
}

/// Prepare the authored cartridge and its statically lifted Sub firmware and program.
///
/// # Errors
/// The probe layout is invalid, the Sub release cannot be recovered, or lifting fails.
pub fn lift_mode1(rom: &[u8], mut cart: Vec<u8>, sub: &[u8]) -> Result<(Bios, Vec<u8>), String> {
    if cart.len() != 0x1000 || sub.len() < 0x20 || sub.len() > 0xa000 || sub.len() & 1 != 0 {
        return Err("invalid Sega CD Mode 1 probe image size".into());
    }
    let mut bios = lift_programs(rom, &[], 0, sub, 0, (true, Some(&cart)), &|_| None)?;
    let upload = bios
        .report
        .sub_image
        .as_ref()
        .ok_or("missing Sega CD system upload")?;
    let start = cart.len() + SP_BASE as usize;
    cart.extend_from_slice(&upload.bytes);
    cart[start..start + sub.len()].copy_from_slice(sub);
    let relift_genesis::Lifted { mut units, .. } = relift_genesis::lift(&cart)?;
    bios.main = units.remove(0).output;
    bios.z80 = None;
    Ok((bios, cart))
}

/// Lift the BIOS and the disc boot program payloads with RAM entry guards.
///
/// # Errors
/// The boot image or a program mapping is invalid, or a lift failed.
pub fn lift_boot(
    rom: &[u8],
    ip: &[u8],
    ip_entry: u32,
    sp: &[u8],
    sp_entry: u32,
) -> Result<Bios, String> {
    lift_boot_media(rom, ip, ip_entry, sp, sp_entry, &|_| None)
}

/// Lift boot and proven later code from a cooked Mode 1 disc source.
///
/// # Errors
/// The boot image or a program mapping is invalid, or a lift failed.
pub fn lift_boot_media(
    rom: &[u8],
    ip: &[u8],
    ip_entry: u32,
    sp: &[u8],
    sp_entry: u32,
    data_sector: &dyn Fn(u32) -> Option<[u8; 2048]>,
) -> Result<Bios, String> {
    lift_programs(rom, ip, ip_entry, sp, sp_entry, (true, None), data_sector)
}

fn lift_programs(
    rom: &[u8],
    ip: &[u8],
    ip_entry: u32,
    sp: &[u8],
    sp_entry: u32,
    (guarded, cartridge): (bool, Option<&[u8]>),
    data_sector: &dyn Fn(u32) -> Option<[u8; 2048]>,
) -> Result<Bios, String> {
    if rom.len() != BIOS_LEN as usize {
        return Err(format!(
            "Sega CD BIOS must be 128 KiB; got {} bytes",
            rom.len()
        ));
    }
    let report = if let Some(cart) = cartridge {
        relift_segacd_analyze::analyze_mode1_cartridge(rom, Config::default(), sp, cart)
    } else {
        analyze_boot_media(
            rom,
            Config::default(),
            ip,
            ip_entry,
            sp,
            sp_entry,
            data_sector,
        )
    };
    check_reset(&report.main, rom, "main")?;
    let upload = report
        .sub_image
        .as_ref()
        .filter(|image| image.moment == Moment::SubRelease)
        .ok_or("Sega CD sub BIOS upload not recovered at CPU release")?;
    let mut image = upload.bytes.clone();
    let start = SP_BASE as usize;
    let end = start.saturating_add(sp.len());
    if end > image.len() {
        return Err("Sega CD system program exceeds PRG RAM".into());
    }
    check_reset(
        report.sub_release.as_ref().unwrap_or(&report.sub),
        &upload.bytes,
        "sub",
    )?;
    image[start..end].copy_from_slice(sp);
    for (&pc, bytes) in &report.sub_stubs {
        let at = pc as usize;
        image[at..at + bytes.len()].copy_from_slice(bytes);
    }
    for later in &report.later_sub {
        let range = later.load.destination_range();
        let range = range.start as usize..range.end as usize;
        image[range].copy_from_slice(&later.bytes);
    }
    let image_id = Sha256::digest(rom).into();
    let mut main_code = code_bytes(&report.main, rom, ip, "main")?;
    for (&pc, bytes) in &report.main_stubs {
        main_code.insert(pc, bytes.to_vec());
    }
    let main_id = if ip.is_empty() {
        image_id
    } else {
        Sha256::new()
            .chain_update(rom)
            .chain_update(ip)
            .finalize()
            .into()
    };
    let main = m68k::emit_with_guard(
        &main_code,
        "segacd_main",
        &["md_main.h", "segacd/main_code.h"],
        ("md_main_read", "md_main_write"),
        main_id,
        guarded && !ip.is_empty(),
    )?;
    let mut previous_by_run = BTreeMap::new();
    let z80 = lift_z80_sequence(
        report
            .z80_uploads
            .iter()
            .filter(|upload| upload.moment != Z80Moment::End)
            .enumerate()
            .map(|(index, upload)| {
                let previous = previous_by_run.insert(upload.run, index);
                Z80Upload {
                    bytes: &upload.bytes,
                    mask: &upload.mask,
                    resume_from: (upload.moment == Z80Moment::BusRelease)
                        .then_some(previous)
                        .flatten(),
                }
            }),
        main_id,
    )?
    .map(|unit| unit.output);
    let disc_code = code_bytes(&report.sub, &image, &[], "sub")?;
    let sub_id = if sp.is_empty() {
        image_id
    } else {
        let mut hash = Sha256::new().chain_update(rom).chain_update(sp);
        for later in &report.later_sub {
            hash.update(later.load.destination().addr.to_be_bytes());
            hash.update(later.entry.to_be_bytes());
            hash.update((later.bytes.len() as u64).to_be_bytes());
            hash.update(&later.bytes);
        }
        hash.finalize().into()
    };
    let io = ("segacd_sub_read", "segacd_sub_write");
    let headers = &["segacd/sub_bus.h"];
    let (sub, sub_overlay) = if let Some(release) = &report.sub_release {
        let mut resident = code_bytes(release, &upload.bytes, &[], "sub release")?;
        let mut replacement = BTreeMap::new();
        for (pc, bytes) in disc_code {
            match resident.entry(pc) {
                std::collections::btree_map::Entry::Vacant(slot) => {
                    slot.insert(bytes);
                }
                std::collections::btree_map::Entry::Occupied(slot) if slot.get() != &bytes => {
                    replacement.insert(pc, bytes);
                }
                _ => {}
            }
        }
        let (sub, next_site) =
            m68k::emit_guarded_from(&resident, "segacd_sub", headers, io, sub_id, true, None)?;
        let (output, _) = m68k::emit_guarded_from(
            &replacement,
            "segacd_sub_sp",
            &["segacd/sub_sp_bus.h"],
            io,
            sub_id,
            true,
            Some(next_site),
        )?;
        let resident_end = start
            + upload.mask[start..]
                .iter()
                .take_while(|&&written| written)
                .count();
        let guard_end = end.max(resident_end);
        resident.retain(|&pc, bytes| {
            let pc = pc as usize;
            cartridge.is_some()
                || (pc < guard_end && pc + bytes.len() > start)
                || report
                    .later_sub
                    .iter()
                    .any(|p| p.load.destination_range().contains(&(pc as u64)))
        });
        (
            sub,
            Some(SubOverlay {
                output,
                guard_end: guard_end as u32,
                resident,
                replacement,
            }),
        )
    } else {
        (
            m68k::emit_with_guard(
                &disc_code,
                "segacd_sub",
                headers,
                io,
                sub_id,
                guarded && !sp.is_empty(),
            )?,
            None,
        )
    };
    Ok(Bios {
        main,
        sub,
        sub_overlay,
        z80,
        report,
    })
}
