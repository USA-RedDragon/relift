//! On-disk offsets independently specified by OSLink.h (OSModuleHeader,
//! OSSectionInfo, OSImportInfo, OSRel): https://github.com/zeldaret/tww/blob/main/libs/dolphin/include/dolphin/os/OSLink.h
use relift_gc_formats::rel::{Kind, Rel};
const FILE: &[u8] = include_bytes!("prog/module.rel");

#[test]
fn devkitppc_module() {
    let m = Rel::parse(FILE).unwrap();
    assert_eq!((m.id, m.version, m.bss_size), (7, 3, 4));
    assert_eq!(m.section_offset, 0x4c);
    assert_eq!(m.sections.len(), 4);
    assert!(m.sections[1].text);
    assert_eq!(m.sections[1].offset, 0x6c);
    assert_eq!(m.sections[3].offset, 0);
    assert_eq!(m.prolog, Some(0x6c));
    assert_eq!(m.epilog, None);
    assert_eq!(m.imports[0].id, 7);
    let r = &m.imports[0].patches;
    assert_eq!(r.len(), 2);
    assert_eq!(
        (r[0].kind, r[0].offset, r[0].section),
        (Kind::Addr16Ha, 2, 1)
    );
    assert_eq!(
        (r[1].kind, r[1].offset, r[1].target),
        (Kind::Addr16Lo, 6, 2)
    );
}

#[test]
fn rejects_truncation_and_bad_records() {
    for end in 0..FILE.len() {
        assert!(Rel::parse(&FILE[..end]).is_err(), "{end}");
    }
    for (at, b) in [
        (3, 0),
        (15, 255),
        (0x30, 5),
        (0x54, 9),
        (0x8b, 8),
        (0x91, 17),
        (0x92, 240),
    ] {
        let mut f = FILE.to_vec();
        f[at] = b;
        assert!(Rel::parse(&f).is_err(), "{at:#x}");
    }
}
