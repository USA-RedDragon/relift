//! Guard the final linked executable, not just a particular dependency's sources.
use sha2::{Digest, Sha256};

/// Fingerprints of nod 2.0.0-alpha.9's retail and debug common-key tables.
/// Fold each window before hashing to keep scanning debug binaries affordable.
#[test]
fn no_wii_common_keys() {
    let image = std::fs::read(env!("CARGO_BIN_EXE_relift")).expect("read relift");
    for window in image.windows(16) {
        let (words, _) = window.as_chunks::<4>();
        let folded = u32::from_le_bytes(words[0])
            ^ u32::from_le_bytes(words[1])
            ^ u32::from_le_bytes(words[2])
            ^ u32::from_le_bytes(words[3]);
        let fingerprint = match folded {
            0x74d6_398e => "de38aeab4fe0c36d828a47e6fd315100e7ce234d3b00aa25e6ad6f5ff2824af8",
            0x1f00_673e => "b9f42ca27a1e178f0f14ebf1a05d486fa8db8d08875336c4e6e8dfae29f2901c",
            0x6899_67a1 => "d830ec964297fdd5a23862d8c8ac851b41ec071e0039abae10f51d5cc8e74308",
            0xdbef_deb6 => "5d8ab8193c88627d542cb1130d729e632222011c851ae390976ad7fe237c3a6a",
            0x5bff_b6bb => "0782e32d34977f87fd2173c8aa151b7df75ba13430056de419195251e7506fd7",
            0xf7e1_5aad => "53eeeb878e77a8929ab8bc684fdeb621cdede69d8cc88ec8761d8609d71f12a6",
            _ => continue,
        };
        assert_ne!(
            Sha256::digest(window)
                .iter()
                .fold(String::new(), |mut s, b| {
                    use std::fmt::Write;
                    write!(s, "{b:02x}").expect("format digest");
                    s
                }),
            fingerprint,
            "Wii key in relift"
        );
    }
}
