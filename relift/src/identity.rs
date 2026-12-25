//! The `identity` and `save` sections from what a guest carries: a Game
//! Boy header, a GBA or DS header, and the identity of a patched ROM (a
//! Switch control NACP is [`crate::switch::nacp`]'s).

use std::collections::BTreeMap;

use relift_gb_formats::{CgbFlag, Header};
use relift_info::{Identity, Patch, Save};

/// Why a header did not give an identity.
#[derive(Debug, PartialEq, Eq)]
pub struct Malformed(pub String);

impl std::fmt::Display for Malformed {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str(&self.0)
    }
}

impl std::error::Error for Malformed {}

pub(crate) use relift_stage::header_text as text;

/// Standard base64 with padding.
#[must_use]
pub fn base64(data: &[u8]) -> String {
    const A: &[u8; 64] = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    let mut out = String::with_capacity(data.len().div_ceil(3) * 4);
    for c in data.chunks(3) {
        let n = (u32::from(c[0]) << 16)
            | (u32::from(*c.get(1).unwrap_or(&0)) << 8)
            | u32::from(*c.get(2).unwrap_or(&0));
        for i in 0..4 {
            if i <= c.len() {
                out.push(char::from(A[((n >> (18 - 6 * i)) & 63) as usize]));
            } else {
                out.push('=');
            }
        }
    }
    out
}

/// The identity and save of a Game Boy or Game Boy Color cartridge.
///
/// # Errors
///
/// The header does not decode.
pub fn from_gb(rom: &[u8]) -> Result<(Identity, Save), Malformed> {
    let h = Header::parse(rom).map_err(|e| Malformed(format!("a Game Boy header: {e}")))?;
    let platform = if h.cgb == CgbFlag::DmgOnly {
        "gb"
    } else {
        "gbc"
    };
    let mut names = BTreeMap::new();
    names.insert("default".to_string(), h.title.clone());
    let f = h.mapper.features;
    let save = if f.battery && f.ram && h.layout.ram_bytes > 0 {
        Save {
            kind: "raw".into(),
            size: Some(h.layout.ram_bytes as u64),
            location: Some("launcher".into()),
            ..Save::default()
        }
    } else {
        Save {
            kind: "none".into(),
            ..Save::default()
        }
    };
    Ok((
        Identity {
            platform: platform.into(),
            title_id: h.manufacturer.clone(),
            names,
            version: Some(h.version.to_string()),
            ..Identity::default()
        },
        save,
    ))
}

/// The identity of a Nintendo DS cartridge: the title, game code and
/// version of its header. Saves are not read yet, so the save is `none`.
///
/// # Errors
///
/// The image is shorter than the header's first 0x20 bytes.
pub fn from_nds(rom: &[u8]) -> Result<(Identity, Save), Malformed> {
    if rom.len() < 0x20 {
        return Err(Malformed(format!(
            "a DS image of {} bytes; the header needs 0x20",
            rom.len()
        )));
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

/// The identity of a patched ROM: its own `patched` identity plus the
/// original as `base`, the patch, and `base_mismatch` when the base the
/// patch declared (`declared_base`, a hash) is not the base's `actual_base`
/// hash.
#[must_use]
pub fn patched(
    base: Identity,
    mut patched: Identity,
    patch: Patch,
    declared_base: Option<&str>,
    actual_base: &str,
) -> Identity {
    patched.base_mismatch = declared_base.is_some_and(|d| !d.eq_ignore_ascii_case(actual_base));
    patched.base = Some(Box::new(base));
    patched.patch = Some(patch);
    patched
}

#[cfg(test)]
mod tests {
    use super::*;
    use relift_gb_formats::synth::{Spec, rom};

    #[test]
    fn base64_pads() {
        assert_eq!(base64(b""), "");
        assert_eq!(base64(b"f"), "Zg==");
        assert_eq!(base64(b"fo"), "Zm8=");
        assert_eq!(base64(b"foo"), "Zm9v");
    }

    #[test]
    fn a_gb_header_gives_platform_title_and_battery_save() {
        let (id, save) = from_gb(&rom(&Spec {
            title: "SYNTHGB".into(),
            cart_type: 0x03,
            rom_size: 1,
            ram_size: 2,
            ..Spec::default()
        }))
        .unwrap();
        assert_eq!(
            (id.platform.as_str(), id.names["default"].as_str()),
            ("gb", "SYNTHGB")
        );
        assert_eq!((save.kind.as_str(), save.size), ("raw", Some(0x2000)));
        let (id, save) = from_gb(&rom(&Spec {
            cgb: 0x80,
            ..Spec::default()
        }))
        .unwrap();
        assert_eq!(id.platform, "gbc");
        assert_eq!(save.kind, "none");
        assert!(from_gb(&[0; 8]).is_err());
    }

    fn patch() -> Patch {
        Patch {
            name: "hack".into(),
            kind: "ips".into(),
            hash: "ab".into(),
        }
    }

    #[test]
    fn a_patched_rom_has_its_own_identity_plus_base_and_a_mismatch_flag() {
        let mut base = Identity {
            platform: "test".into(),
            ..Identity::default()
        };
        base.names.insert("default".into(), "SYNTHGA".into());
        let mut own = base.clone();
        own.names.insert("default".into(), "SYNTHGA HACK".into());
        let ok = patched(base.clone(), own.clone(), patch(), Some("AA"), "aa");
        assert!(!ok.base_mismatch);
        assert_eq!(ok.names["default"], "SYNTHGA HACK");
        assert_eq!(ok.base.as_deref(), Some(&base));
        assert_eq!(ok.patch, Some(patch()));
        let bad = patched(base.clone(), own.clone(), patch(), Some("bb"), "aa");
        assert!(bad.base_mismatch);
        let undeclared = patched(base, own, patch(), None, "aa");
        assert!(!undeclared.base_mismatch);
    }
}
