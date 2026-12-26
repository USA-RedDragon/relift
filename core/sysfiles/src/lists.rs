//! One list of system-file slots per guest. A guest that takes a file
//! from the user's console adds its list here and to [`for_project`].

use crate::{Sizes, SystemFile};

const KIB: usize = 1024;

/// The Odyssey 2's 8048 internal ROM and 8244 character ROM.
pub const ODYSSEY2: &[SystemFile] = &[
    SystemFile {
        key: "bios",
        name: "BIOS",
        what: "The console's built-in start-up program.",
        required: true,
        sizes: Sizes::OneOf(&[KIB]),
        pins: &[],
        fallback: None,
        staged: "bios.bin",
    },
    SystemFile {
        key: "charset",
        name: "Character ROM",
        what: "The letters and symbols the console draws on screen.",
        required: true,
        sizes: Sizes::OneOf(&[KIB / 2]),
        pins: &[],
        fallback: None,
        staged: "charset.bin",
    },
];

/// The Channel F's one or two PSU ROMs.
pub const CHANNELF: &[SystemFile] = &[SystemFile {
    key: "bios",
    name: "BIOS",
    what: "The console's built-in start-up program.",
    required: false,
    sizes: Sizes::OneOf(&[KIB, 2 * KIB]),
    pins: &[],
    fallback: Some("relift's built-in Channel F BIOS"),
    staged: "bios.bin",
}];

/// ColecoVision's 8 KiB BIOS.
pub const COLECOVISION: &[SystemFile] = &[SystemFile {
    key: "bios",
    name: "BIOS",
    what: "The console's built-in start-up program.",
    required: false,
    sizes: Sizes::UpTo(8 * KIB),
    pins: &[],
    fallback: Some("the ColecoJam BIOS, built into relift"),
    staged: "bios.bin",
}];

/// MSX1's main ROM.
pub const MSX1: &[SystemFile] = &[SystemFile {
    key: "bios",
    name: "BIOS",
    what: "The computer's built-in start-up program.",
    required: false,
    sizes: Sizes::UpTo(32 * KIB),
    pins: &[],
    fallback: Some("the C-BIOS, built into relift"),
    staged: "bios.bin",
}];

/// The 3DS shared system font.
pub const N3DS: &[SystemFile] = &[SystemFile {
    key: "font",
    name: "System font",
    what: "The text style games use for menus and messages.",
    required: false,
    sizes: Sizes::UpTo(4 * 0x33_2000),
    pins: &[],
    fallback: Some("the font built into relift"),
    staged: "font.bin",
}];

/// The Atari 8-bit OS ROM.
pub const ATARI8: &[SystemFile] = &[SystemFile {
    key: "os",
    name: "OS ROM",
    what: "The Atari's built-in operating system.",
    required: false,
    sizes: Sizes::OneOf(&[10 * KIB, 16 * KIB]),
    pins: &[],
    fallback: Some("AltirraOS, built into relift"),
    staged: "os.rom",
}];

/// The Nintendo 64's 64DD IPL.
pub const N64: &[SystemFile] = &[SystemFile {
    key: "ipl",
    name: "64DD IPL",
    what: "The 64DD's built-in start-up program and fonts.",
    required: false,
    sizes: Sizes::UpTo(4 * KIB * KIB),
    pins: &[],
    fallback: Some("the high-level 64DD start-up, built into relift"),
    staged: "ipl.n64",
}];

/// The Mega-CD and Sega CD boot ROM: the main 68000's vectors and boot
/// code and the sub 68000's BIOS program, lifted ahead of time on both
/// CPUs. The ROM is 1 Mbit (128 KiB) on every model (Sega Retro, "Sega
/// Mega-CD/Technical specifications", System Boot ROM); no larger dump is
/// documented.
pub const SEGACD: &[SystemFile] = &[SystemFile {
    key: "bios",
    name: "BIOS",
    what: "The Mega-CD's built-in start-up program and CD system.",
    required: true,
    sizes: Sizes::OneOf(&[128 * KIB]),
    pins: &[],
    fallback: None,
    staged: "bios.bin",
}];

/// The Commodore 64's KERNAL, BASIC and character ROMs.
pub const C64: &[SystemFile] = &[
    SystemFile {
        key: "kernal",
        name: "KERNAL ROM",
        what: "Starts the Commodore 64 unless an Ultimax cartridge starts it instead.",
        required: false,
        sizes: Sizes::OneOf(&[8 * KIB]),
        pins: &[],
        fallback: None,
        staged: "kernal.bin",
    },
    SystemFile {
        key: "basic",
        name: "BASIC ROM",
        what: "Starts programs loaded from a program, disk or tape file.",
        required: false,
        sizes: Sizes::OneOf(&[8 * KIB]),
        pins: &[],
        fallback: None,
        staged: "basic.bin",
    },
    SystemFile {
        key: "chargen",
        name: "Character ROM",
        what: "Supplies the letters and symbols used by the built-in character set.",
        required: false,
        sizes: Sizes::OneOf(&[4 * KIB]),
        pins: &[],
        fallback: None,
        staged: "chargen.bin",
    },
];

/// Every guest's list.
pub const ALL: &[&[SystemFile]] = &[
    ODYSSEY2,
    CHANNELF,
    COLECOVISION,
    MSX1,
    N3DS,
    ATARI8,
    N64,
    SEGACD,
    C64,
];

/// Whether some guest has a slot named `key`.
#[must_use]
pub fn is_slot(key: &str) -> bool {
    ALL.iter().any(|l| l.iter().any(|s| s.key == key))
}

/// The slots of a project: its guest's key (`[game] guest`) and `[game]
/// console` where a guest has several machines. A guest with no list takes
/// no system file.
#[must_use]
pub fn for_project(guest: &str, console: Option<&str>) -> &'static [SystemFile] {
    match (guest, console) {
        ("odyssey2", _) => ODYSSEY2,
        ("channelf", _) => CHANNELF,
        ("sms", Some("cv")) => COLECOVISION,
        ("sms", Some("msx1")) => MSX1,
        ("3ds", _) => N3DS,
        ("a8", _) => ATARI8,
        ("n64", _) => N64,
        ("segacd", _) => SEGACD,
        ("c64", _) => C64,
        _ => &[],
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn lists_are_well_formed() {
        for list in ALL {
            let mut keys: Vec<_> = list.iter().map(|s| s.key).collect();
            keys.sort_unstable();
            keys.dedup();
            assert_eq!(keys.len(), list.len());
            for slot in *list {
                assert!(!slot.required || slot.fallback.is_none(), "{}", slot.key);
                assert!(slot.what.ends_with('.'));
                for pin in slot.pins {
                    assert!(pin.len() == 64 && pin.bytes().all(|b| b.is_ascii_hexdigit()));
                }
            }
        }
    }

    #[test]
    fn guests_without_files_have_no_list() {
        assert!(for_project("gba", None).is_empty());
        assert!(for_project("sms", Some("sms")).is_empty());
        assert_eq!(for_project("sms", Some("cv")).len(), 1);
        assert_eq!(for_project("odyssey2", None).len(), 2);
        assert_eq!(for_project("segacd", None), SEGACD);
        assert_eq!(for_project("c64", None), C64);
        for key in ["kernal", "basic", "chargen"] {
            assert!(is_slot(key));
        }
    }

    #[test]
    fn the_segacd_bios_is_required_and_128_kib() {
        let bios = crate::slot(SEGACD, "bios").unwrap();
        assert!(bios.required && bios.fallback.is_none());
        assert!(bios.sizes.accepts(128 * KIB));
        assert!(!bios.sizes.accepts(64 * KIB) && !bios.sizes.accepts(256 * KIB));
        assert_eq!(bios.staged, "bios.bin");
        assert!(ALL.contains(&SEGACD));
    }
}
