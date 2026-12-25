//! The `identity` and `save` sections from what a guest carries: a Game
//! Boy header, a GBA or DS header, and the identity of a patched ROM (a
//! Switch control NACP is [`crate::switch::nacp`]'s).

use relift_info::{Identity, Patch};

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

    #[test]
    fn base64_pads() {
        assert_eq!(base64(b""), "");
        assert_eq!(base64(b"f"), "Zg==");
        assert_eq!(base64(b"fo"), "Zm8=");
        assert_eq!(base64(b"foo"), "Zm9v");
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
