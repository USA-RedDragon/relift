//! The identity and save of a Game Boy Advance cartridge, from its header.

use std::collections::BTreeMap;

use relift_info::{Identity, Save};
use relift_stage::{BoxError, header_text as text};

const GBA_HEADER: usize = 0xC0;

const GBA_SAVE_TAGS: [(&[u8], &str, u64); 6] = [
    (b"EEPROM_V", "EEPROM", 0x2000),
    (b"SRAM_V", "SRAM", 0x8000),
    (b"FLASH_V", "Flash 64K", 0x10000),
    (b"FLASH512_V", "Flash 64K", 0x10000),
    (b"FLASH1M_V", "Flash 128K", 0x20000),
    (b"SRAM_F_V", "SRAM", 0x8000),
];

/// The identity and save of a GBA cartridge: the title, game code, maker
/// code and version of the header, and the save library tag the ROM carries
/// (EEPROM defaults to 8 KiB here: the size is only known from the game's
/// accesses).
///
/// # Errors
///
/// The image is shorter than a GBA header.
pub fn from_gba(rom: &[u8]) -> Result<(Identity, Save), BoxError> {
    if rom.len() < GBA_HEADER {
        return Err(format!(
            "a GBA image of {} bytes; the header needs {GBA_HEADER}",
            rom.len()
        )
        .into());
    }
    let title = text(&rom[0xA0..0xAC]);
    let code = text(&rom[0xAC..0xB0]);
    let mut names = BTreeMap::new();
    names.insert("default".to_string(), title);
    let id = Identity {
        platform: "gba".into(),
        title_id: (!code.is_empty()).then_some(code),
        names,
        version: Some(rom[0xBC].to_string()),
        ..Identity::default()
    };
    let mut found: Option<(usize, &str, u64)> = None;
    for (tag, chip, size) in GBA_SAVE_TAGS {
        if let Some(at) = rom.windows(tag.len()).position(|w| w == tag)
            && found.is_none_or(|(a, _, _)| at < a)
        {
            found = Some((at, chip, size));
        }
    }
    let save = match found {
        Some((_, chip, size)) => Save {
            kind: "raw".into(),
            size: Some(size),
            chip: Some(chip.into()),
            location: Some("launcher".into()),
            ..Save::default()
        },
        None => Save {
            kind: "none".into(),
            ..Save::default()
        },
    };
    Ok((id, save))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn gba(tag: &[u8]) -> Vec<u8> {
        let mut r = vec![0u8; 0x400];
        r[0xA0..0xA7].copy_from_slice(b"SYNTHGA");
        r[0xAC..0xB0].copy_from_slice(b"ABCE");
        r[0xBC] = 3;
        r[0x200..0x200 + tag.len()].copy_from_slice(tag);
        r
    }

    #[test]
    fn a_gba_header_gives_code_version_and_save_chip() {
        let (id, save) = from_gba(&gba(b"EEPROM_V124")).unwrap();
        assert_eq!(id.platform, "gba");
        assert_eq!(id.title_id.as_deref(), Some("ABCE"));
        assert_eq!(id.names["default"], "SYNTHGA");
        assert_eq!(id.version.as_deref(), Some("3"));
        assert_eq!(save.chip.as_deref(), Some("EEPROM"));
        let (_, save) = from_gba(&gba(b"FLASH1M_V103")).unwrap();
        assert_eq!(
            (save.chip.as_deref(), save.size),
            (Some("Flash 128K"), Some(0x20000))
        );
        let (_, save) = from_gba(&gba(b"")).unwrap();
        assert_eq!(save.kind, "none");
        assert!(from_gba(&[0; 0x40]).is_err());
    }
}
