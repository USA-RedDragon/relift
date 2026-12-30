use crate::table::{Op, Table};
use std::sync::LazyLock;

/// AMD RDNA ISA (September 2020), §§12.7, 12.12 and chapter 13. The
/// corresponding fused forms have the same operand layouts, not the same arithmetic.
pub fn table() -> &'static Table {
    static TABLE: LazyLock<Table> = LazyLock::new(|| {
        let base = &crate::gfx10_3::table::TABLE;
        let mut ops = base.ops.to_vec();
        let mut encodings = base.encodings.to_vec();
        for e in &mut encodings {
            let mut entries = e.ops.to_vec();
            for &(code, index) in e.ops {
                let op = &mut ops[usize::from(index)];
                let (opcode, name) = match op.name {
                    "V_FMAC_LEGACY_F32" => {
                        op.name = "V_MAC_LEGACY_F32";
                        continue;
                    }
                    "V_FMA_LEGACY_F32" => {
                        op.name = "V_MAD_LEGACY_F32";
                        continue;
                    }
                    "V_FMAC_F32" if code == 43 => (31, "V_MAC_F32"),
                    "V_FMAC_F32" if code == 299 => (287, "V_MAC_F32"),
                    "V_FMA_F32" => (321, "V_MAD_F32"),
                    "V_FMAMK_F32" => (32, "V_MADMK_F32"),
                    "V_FMAAK_F32" => (33, "V_MADAK_F32"),
                    "IMAGE_SAMPLE" if matches!(e.name, "ENC_MIMG" | "MIMG_NSA1") => {
                        (160, "IMAGE_SAMPLE")
                    }
                    "IMAGE_SAMPLE_B" if matches!(e.name, "ENC_MIMG" | "MIMG_NSA1") => {
                        (165, "IMAGE_SAMPLE_B")
                    }
                    _ => continue,
                };
                let extra = Op {
                    opcode,
                    name,
                    ..*op
                };
                entries.push((opcode, u16::try_from(ops.len()).expect("AMD opcode index")));
                ops.push(extra);
            }
            if entries.len() != e.ops.len() {
                entries.sort_unstable();
                assert!(entries.windows(2).all(|p| p[0].0 != p[1].0));
                e.ops = entries.leak();
            }
        }
        Table {
            arch: "PS5",
            encodings: encodings.leak(),
            ops: ops.leak(),
            ..*base
        }
    });
    &TABLE
}

/// GFX10.3-only or unverified extensions. Keep their names for diagnostics.
pub fn unverified(name: &str) -> bool {
    matches!(
        name,
        "V_MAC_LEGACY_F32"
            | "V_MAD_LEGACY_F32"
            | "BUFFER_ATOMIC_CSUB"
            | "GLOBAL_ATOMIC_CSUB"
            | "GLOBAL_LOAD_DWORD_ADDTID"
            | "GLOBAL_STORE_DWORD_ADDTID"
            | "IMAGE_MSAA_LOAD"
            | "IMAGE_BVH64_INTERSECT_RAY"
            | "IMAGE_BVH_INTERSECT_RAY"
            | "IMAGE_GATHER4H_PCK"
            | "IMAGE_GATHER8H_PCK"
    ) || name.starts_with("V_DOT")
        || (name.starts_with("IMAGE_")
            && (name.contains("_BY2")
                || name.contains("_BY4")
                || name.contains("_PCK2")
                || name.contains("_PCK4")))
}
/// No public name. Matched IMAGE_SAMPLE (32) on gfx1036 across masks, filters,
/// formats, wrap modes and implicit LOD; not measured on PS5 gfx1013.
pub(crate) fn sample_160(raw: &[u32; crate::decode::MAX_WORDS]) -> bool {
    if raw[1] >> 30 != 0 {
        return sample_160_a16(raw);
    }
    raw[0] & 0xf00 != 0
        && match raw[0] & !0xf00 {
            0xf080_0009 | 0xf080_0029 => true,
            0xf080_000b => raw[2] <= 255,
            0xf080_002b => sample_160_nsa_array(raw),
            _ => false,
        }
}

pub(crate) fn sample_160_nsa_array(raw: &[u32; crate::decode::MAX_WORDS]) -> bool {
    raw[0] & !0xf00 == 0xf080_002b
        && raw[2] <= 0xffff
        && match (raw[0] >> 8) & 15 {
            10 => raw[1] >> 30 == 0,
            3 | 6 | 7 | 8 => raw[1] >> 26 == 0,
            _ => false,
        }
}

pub(crate) fn sample_160_a16(raw: &[u32; crate::decode::MAX_WORDS]) -> bool {
    (raw[0] & !0xf00 == 0xf080_0009 && raw[0] & 0xf00 != 0 && raw[1] >> 30 == 1)
        || (raw[1] >> 26 == 16
            && match raw[0] {
                0xf080_0329 => true,
                0xf080_032b | 0xf080_072b => raw[2] <= 255,
                _ => false,
            })
}

pub(crate) fn sample_165(raw: &[u32; crate::decode::MAX_WORDS]) -> bool {
    let mask = (raw[0] >> 8) & 15;
    raw[1] >> 26 == 0
        && match raw[0] & !0xf00 {
            0xf094_0009 => matches!(mask, 1 | 3 | 7 | 10 | 15),
            0xf094_000b => matches!(mask, 1 | 7 | 8 | 15) && raw[2] <= 0xffff,
            _ => false,
        }
}
