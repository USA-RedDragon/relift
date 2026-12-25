//! The identity and save of a Nintendo DS cartridge, from its header.

use std::collections::BTreeMap;

use relift_info::{Identity, Save};
use relift_stage::{BoxError, header_text as text};

/// The identity of a Nintendo DS cartridge: the title, game code and
/// version of its header. Saves are not read yet, so the save is `none`.
///
/// # Errors
///
/// The image is shorter than the header's first 0x20 bytes.
pub fn from_nds(rom: &[u8]) -> Result<(Identity, Save), BoxError> {
    if rom.len() < 0x20 {
        return Err(format!("a DS image of {} bytes; the header needs 0x20", rom.len()).into());
    }
    let code = text(&rom[0x0C..0x10]);
    let mut names = BTreeMap::new();
    names.insert("default".to_string(), text(&rom[..0x0C]));
    let id = Identity {
        platform: "nds".into(),
        title_id: (!code.is_empty()).then_some(code),
        names,
        version: Some(rom[0x1E].to_string()),
        ..Identity::default()
    };
    let save = Save {
        kind: "none".into(),
        ..Save::default()
    };
    Ok((id, save))
}

#[cfg(test)]
mod tests {
    #[test]
    fn a_ds_header_gives_its_title_code_and_version() {
        let mut rom = vec![0u8; 0x200];
        rom[..4].copy_from_slice(b"TEST");
        rom[0x0C..0x10].copy_from_slice(b"ATSE");
        rom[0x1E] = 2;
        let (id, save) = super::from_nds(&rom).unwrap();
        assert_eq!(id.platform, "nds");
        assert_eq!(id.names["default"], "TEST");
        assert_eq!(id.title_id.as_deref(), Some("ATSE"));
        assert_eq!(id.version.as_deref(), Some("2"));
        assert_eq!(save.kind, "none");
        assert!(super::from_nds(&[0; 0x10]).is_err());
    }
}
