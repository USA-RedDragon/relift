//! Static units for both 68000s of the Sega CD boot ROM.

use std::collections::BTreeMap;

use relift_emit::Output;
use relift_genesis::m68k;
use relift_segacd_analyze::{BIOS_LEN, Code, Config, Moment, Report, analyze_with_sp};
use sha2::{Digest, Sha256};

/// The separately linked CPU units and their discovery evidence.
#[derive(Debug)]
pub struct Bios {
    pub main: Output,
    pub sub: Output,
    pub report: Report,
}

fn code_bytes(code: &Code, image: &[u8], side: &str) -> Result<BTreeMap<u32, Vec<u8>>, String> {
    code.instructions
        .iter()
        .map(|(&pc, &length)| {
            let start = pc as usize;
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
/// Returns an error for invalid boot code or an overlapping system program.
pub fn lift_with_sp(rom: &[u8], sp: &[u8]) -> Result<Bios, String> {
    if rom.len() != BIOS_LEN as usize {
        return Err(format!(
            "Sega CD BIOS must be 128 KiB; got {} bytes",
            rom.len()
        ));
    }
    let report = analyze_with_sp(rom, Config::default(), sp);
    check_reset(&report.main, rom, "main")?;
    let upload = report
        .sub_image
        .as_ref()
        .filter(|image| image.moment == Moment::SubRelease)
        .ok_or("Sega CD sub BIOS upload not recovered at CPU release")?;
    let mut image = upload.bytes.clone();
    let end = 0x6000 + sp.len();
    if end > image.len() || upload.mask[0x6000..end].contains(&true) {
        return Err("Sega CD system program overlaps BIOS or exceeds PRG RAM".into());
    }
    check_reset(&report.sub, &upload.bytes, "sub")?;
    image[0x6000..end].copy_from_slice(sp);
    let image_id = Sha256::digest(rom).into();
    let mut main_code = code_bytes(&report.main, rom, "main")?;
    for (&pc, bytes) in &report.main_stubs {
        main_code.insert(pc, bytes.to_vec());
    }
    let main = m68k::emit(
        &main_code,
        "segacd_main",
        &["md_main.h"],
        ("md_main_read", "md_main_write"),
        image_id,
    )?;
    let sub = m68k::emit(
        &code_bytes(&report.sub, &image, "sub")?,
        "segacd_sub",
        &["segacd/sub_bus.h"],
        ("segacd_sub_read", "segacd_sub_write"),
        if sp.is_empty() {
            image_id
        } else {
            Sha256::new()
                .chain_update(rom)
                .chain_update(sp)
                .finalize()
                .into()
        },
    )?;
    Ok(Bios { main, sub, report })
}
