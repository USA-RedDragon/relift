//! The register table (see the crate docs for the source).

use crate::Reg;
pub use crate::regs_table::REGS;

/// The register whose first offset is exactly `byte`, else the one that
/// contains it.
pub fn by_offset(byte: u32) -> Option<&'static Reg> {
    REGS.iter().find(|r| r.byte == byte).or_else(|| {
        REGS.iter()
            .filter(|r| r.last.is_some())
            .find(|r| r.contains(byte))
    })
}

/// The register called `name` (arrays are named with their bracket range,
/// as in the guide, e.g. `PA_SC_VPORT_SCISSOR_[0-15]_TL`).
pub fn by_name(name: &str) -> Option<&'static Reg> {
    REGS.iter().find(|r| r.name == name)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::Access;

    #[test]
    fn known_registers() {
        let r = by_name("SQ_PGM_START_PS").unwrap();
        assert_eq!((r.byte, r.access), (0x28840, Access::ReadWrite));
        assert_eq!(by_name("PA_SC_SCREEN_SCISSOR_TL").unwrap().byte, 0x28030);
        let tl = by_name("PA_SC_SCREEN_SCISSOR_TL").unwrap();
        let f = tl.field("TL_Y").unwrap();
        assert_eq!((f.hi, f.lo), (30, 16));
        assert_eq!(f.get(5 << 16 | 3), 5);
        assert_eq!(by_name("CB_COLOR[0-7]_BASE").unwrap().byte, 0x28040);
        assert_eq!(by_offset(0x28048).unwrap().name, "CB_COLOR[0-7]_BASE");
        assert_eq!(by_offset(0x28000).unwrap().name, "DB_DEPTH_SIZE");
    }

    #[test]
    fn table_is_sorted_and_unique() {
        for w in REGS.windows(2) {
            assert!((w[0].byte, w[0].name) < (w[1].byte, w[1].name));
        }
        assert!(REGS.len() > 300);
    }
}
