//! E32 images: synthetic round trips through [`E32Builder`] and every
//! malformed case the reader names.

use relift_symbian_formats::e32::{
    Cpu, E32Builder, E32Error, E32Image, HEADER_SIZE, HeaderFormat, ImageKind, Priority, RelocKind,
};
use relift_symbian_formats::{crc16, uid_checksum};

const APP_UID: u32 = 0x1000_0F00;

fn demo() -> E32Builder {
    let mut text = Vec::new();
    for i in 0..0x440u32 {
        text.extend_from_slice(&(0xE1A0_0000 | i).to_le_bytes());
    }
    let mut b = E32Builder::new([0x1000_0079, 0x1000_39CE, APP_UID]);
    b.text = text;
    b.data = vec![1, 2, 3, 4, 5, 6, 7, 8, 9];
    b.bss_size = 0x40;
    b.entry = 0x10;
    b.code_base = 0x1000_0000;
    b.data_base = 0x0040_0000;
    b.flags = 0x01;
    b.imports = vec![
        ("EUSER".to_string(), vec![5, 1, 300]),
        ("AVKON".to_string(), vec![12]),
    ];
    b.exports = vec![0x0, 0x20];
    b.code_relocs = vec![0x04, 0x08, 0x1004];
    b.data_relocs = vec![0x0];
    b.version = (1, 0, 175);
    b.time = 0x00E0_1234_5678_9ABC;
    b
}

#[test]
fn the_checksums_match_known_values() {
    assert_eq!(crc16(*b"123456789"), 0x31C3);
    assert_eq!(
        uid_checksum(0x1000_0079, 0x1000_39CE, 0x1000_0F00),
        0x9AA8_1C80
    );
    assert_eq!(uid_checksum(0x1000_007A, 0, 0), 0x045A_C39E);
}

#[test]
fn a_built_image_reads_back_field_for_field() {
    let bytes = demo().build();
    let img = E32Image::parse(&bytes).expect("parses");
    let h = &img.header;
    assert_eq!(h.uids, [0x1000_0079, 0x1000_39CE, APP_UID]);
    assert_eq!(h.uid_check, uid_checksum(0x1000_0079, 0x1000_39CE, APP_UID));
    assert_eq!(h.cpu, Cpu::Arm);
    assert!(h.cpu.is_lifted());
    assert_eq!(h.version, (1, 0, 175));
    assert_eq!(h.time, 0x00E0_1234_5678_9ABC);
    assert!(h.flags.dll());
    assert!(!h.flags.no_call_entry());
    assert!(!h.flags.fixed_address());
    assert_eq!(h.text_size, 0x1100);
    assert_eq!(h.code_size, 0x1100 + 4 * 5 + 8);
    assert_eq!(h.data_size, 12);
    assert_eq!(h.bss_size, 0x40);
    assert_eq!(h.entry, 0x10);
    assert_eq!(h.code_base, 0x1000_0000);
    assert_eq!(h.data_base, 0x0040_0000);
    assert_eq!(h.priority, Priority::Foreground);
    assert_eq!(h.heap_min, 0x1000);
    assert_eq!(h.heap_max, 0x10_0000);
    assert_eq!(h.stack, 0x2000);
    assert_eq!(h.code_offset as usize, HEADER_SIZE);
    assert_eq!(img.kind(), ImageKind::App { uid: APP_UID });

    assert_eq!(img.imports.len(), 2);
    assert_eq!(img.imports[0].dll, "EUSER");
    assert_eq!(img.imports[0].ordinals, vec![5, 1, 300]);
    assert_eq!(img.imports[1].dll, "AVKON");
    assert_eq!(img.imports[1].ordinals, vec![12]);
    assert_eq!(img.iat().expect("iat"), vec![5, 1, 300, 12]);

    assert_eq!(img.exports.len(), 2);
    assert_eq!(img.exports[0].ordinal, 1);
    assert_eq!(img.exports[0].code_offset, 0);
    assert_eq!(img.exports[1].ordinal, 2);
    assert_eq!(img.exports[1].code_offset, 0x20);

    let crel: Vec<_> = img.code_relocs.iter().map(|r| (r.offset, r.kind)).collect();
    assert_eq!(
        crel,
        vec![
            (0x04, RelocKind::Inferred),
            (0x08, RelocKind::Inferred),
            (0x1004, RelocKind::Inferred)
        ]
    );
    assert_eq!(img.code_relocs[2].page, 0x1000);
    assert_eq!(img.data_relocs.len(), 1);
    assert_eq!(img.code().len(), h.code_size as usize);
    assert_eq!(&img.data()[..9], &[1, 2, 3, 4, 5, 6, 7, 8, 9]);
}

#[test]
fn image_kinds_follow_the_uids() {
    let mut b = demo();
    b.uids = [0x1000_007A, 0, 0x1000_1234];
    b.flags = 0;
    let img = E32Image::parse(&b.build()).expect("exe");
    assert_eq!(img.kind(), ImageKind::Exe);
    b.uids = [0x1000_0079, 0x1000_0008, 0];
    let img = E32Image::parse(&b.build()).expect("dll");
    assert_eq!(img.kind(), ImageKind::Dll);
    b.uids = [0x1234_5678, 0, 0];
    let img = E32Image::parse(&b.build()).expect("other");
    assert_eq!(img.kind(), ImageKind::Other { uid1: 0x1234_5678 });
}

#[test]
fn flags_cpus_and_priorities_are_named() {
    let mut b = demo();
    b.flags = 0x06;
    b.cpu = 0x1000;
    b.priority = 950;
    let img = E32Image::parse(&b.build()).expect("parses");
    assert!(!img.header.flags.dll());
    assert!(img.header.flags.no_call_entry());
    assert!(img.header.flags.fixed_address());
    assert_eq!(img.header.cpu, Cpu::X86);
    assert!(!img.header.cpu.is_lifted());
    assert_eq!(img.header.priority, Priority::Supervisor);
    for (raw, cpu) in [
        (0x2001, Cpu::ArmV5),
        (0, Cpu::Unknown),
        (0x7777, Cpu::Other(0x7777)),
    ] {
        b.cpu = raw;
        let img = E32Image::parse(&b.build()).expect("parses");
        assert_eq!(img.header.cpu, cpu);
    }
    b.priority = 351;
    let img = E32Image::parse(&b.build()).expect("parses");
    assert_eq!(img.header.priority, Priority::Other(351));
}

#[test]
fn an_image_without_imports_exports_or_relocations_has_zero_offsets() {
    let mut b = E32Builder::new([0x1000_007A, 0, 0]);
    b.text = vec![0; 16];
    let bytes = b.build();
    let img = E32Image::parse(&bytes).expect("parses");
    assert_eq!(img.header.data_offset, 0);
    assert_eq!(img.header.import_offset, 0);
    assert_eq!(img.header.code_reloc_offset, 0);
    assert_eq!(img.header.data_reloc_offset, 0);
    assert_eq!(img.header.export_dir_offset, 0);
    assert!(img.imports.is_empty() && img.exports.is_empty());
    assert!(img.code_relocs.is_empty() && img.data_relocs.is_empty());
    assert_eq!(bytes.len(), HEADER_SIZE + 16);
}

fn put(bytes: &mut [u8], at: usize, v: u32) {
    bytes[at..at + 4].copy_from_slice(&v.to_le_bytes());
}

fn get(bytes: &[u8], at: usize) -> u32 {
    u32::from_le_bytes(bytes[at..at + 4].try_into().expect("4 bytes"))
}

fn err(bytes: &[u8]) -> E32Error {
    E32Image::parse(bytes).expect_err("must be rejected")
}

#[test]
fn a_short_file_is_named() {
    let bytes = demo().build();
    assert!(matches!(
        err(&bytes[..100]),
        E32Error::TooShort { len: 100 }
    ));
    assert!(matches!(err(&[]), E32Error::TooShort { len: 0 }));
}

#[test]
fn a_bad_signature_is_named() {
    let mut bytes = demo().build();
    put(&mut bytes, 16, 0x1234_5678);
    assert!(matches!(
        err(&bytes),
        E32Error::BadSignature { found: 0x1234_5678 }
    ));
}

#[test]
fn a_bad_uid_checksum_is_named() {
    let mut bytes = demo().build();
    let stored = get(&bytes, 12) ^ 1;
    put(&mut bytes, 12, stored);
    assert!(matches!(err(&bytes), E32Error::UidChecksum { stored: s, .. } if s == stored));
}

#[test]
fn bad_code_and_data_checksums_are_named() {
    let mut bytes = demo().build();
    bytes[HEADER_SIZE] ^= 0x80;
    assert!(matches!(err(&bytes), E32Error::CodeChecksum { .. }));
    let mut bytes = demo().build();
    let data = get(&bytes, 104) as usize;
    bytes[data] ^= 0x80;
    assert!(matches!(err(&bytes), E32Error::DataChecksum { .. }));
}

#[test]
fn sections_outside_the_file_are_named() {
    for (field, what) in [
        (48, "code"),
        (52, "data"),
        (100, "code"),
        (104, "data"),
        (108, "import section"),
        (112, "code relocations"),
        (116, "data relocations"),
    ] {
        let mut bytes = demo().build();
        put(&mut bytes, field, 0x7FFF_0000);
        match err(&bytes) {
            E32Error::OutOfBounds { what: w, .. } => assert_eq!(w, what, "field {field}"),
            other => panic!("field {field}: {other:?}"),
        }
    }
}

#[test]
fn negative_sizes_are_named() {
    for field in [48, 52, 68, 84, 92, 96] {
        let mut bytes = demo().build();
        put(&mut bytes, field, 0xFFFF_FFF0);
        assert!(
            matches!(err(&bytes), E32Error::NegativeSize { .. }),
            "field {field}"
        );
    }
}

#[test]
fn a_text_size_past_the_code_is_named() {
    let mut bytes = demo().build();
    let code = get(&bytes, 48);
    put(&mut bytes, 96, code + 4);
    assert!(matches!(err(&bytes), E32Error::TextSize { .. }));
}

#[test]
fn an_entry_outside_the_code_is_named() {
    let mut bytes = demo().build();
    let code = get(&bytes, 48);
    put(&mut bytes, 72, code);
    assert!(matches!(err(&bytes), E32Error::EntryOutsideCode { .. }));
}

#[test]
fn a_dll_name_outside_the_import_section_is_named() {
    let mut bytes = demo().build();
    let imp = get(&bytes, 108) as usize;
    put(&mut bytes, imp + 4, 0x10_0000);
    assert!(matches!(err(&bytes), E32Error::Import { .. }));
}

#[test]
fn an_import_count_past_the_section_is_named() {
    let mut bytes = demo().build();
    let imp = get(&bytes, 108) as usize;
    put(&mut bytes, imp + 8, 0x10_0000);
    assert!(matches!(err(&bytes), E32Error::Import { .. }));
    let mut bytes = demo().build();
    put(&mut bytes, imp + 8, 0xFFFF_FFFF);
    assert!(matches!(err(&bytes), E32Error::Import { .. }));
}

#[test]
fn an_unterminated_dll_name_is_named() {
    let mut b = demo();
    b.imports = vec![("EUSER".to_string(), vec![1])];
    let mut bytes = b.build();
    let imp = get(&bytes, 108) as usize;
    let size = get(&bytes, imp) as usize;
    for byte in &mut bytes[imp + 16..imp + size] {
        *byte = b'A';
    }
    assert!(matches!(err(&bytes), E32Error::Import { .. }));
}

#[test]
fn too_many_dll_references_are_named() {
    let mut bytes = demo().build();
    put(&mut bytes, 84, 1000);
    assert!(matches!(err(&bytes), E32Error::Import { .. }));
}

#[test]
fn an_export_directory_outside_the_code_is_named() {
    let mut bytes = demo().build();
    put(&mut bytes, 88, 4);
    assert!(matches!(err(&bytes), E32Error::Exports { .. }));
    let mut bytes = demo().build();
    put(&mut bytes, 92, 0x1000);
    assert!(matches!(err(&bytes), E32Error::Exports { .. }));
}

#[test]
fn an_export_pointing_outside_the_code_is_named() {
    let mut bytes = demo().build();
    let dir = get(&bytes, 88) as usize;
    put(&mut bytes, dir, 0x10_0000);
    let bytes = fix_code_checksum(bytes);
    assert!(matches!(
        err(&bytes),
        E32Error::ExportOutsideCode { ordinal: 1, .. }
    ));
}

fn fix_code_checksum(mut bytes: Vec<u8>) -> Vec<u8> {
    let off = get(&bytes, 100) as usize;
    let size = get(&bytes, 48) as usize;
    let sum = relift_symbian_formats::word_sum(&bytes[off..off + size]);
    put(&mut bytes, 24, sum);
    bytes
}

#[test]
fn a_relocation_block_past_its_section_is_named() {
    let mut bytes = demo().build();
    let rel = get(&bytes, 112) as usize;
    put(&mut bytes, rel + 12, 0x1000);
    assert!(matches!(err(&bytes), E32Error::Reloc { .. }));
}

#[test]
fn a_short_relocation_block_is_named() {
    let mut bytes = demo().build();
    let rel = get(&bytes, 112) as usize;
    put(&mut bytes, rel + 12, 4);
    assert!(matches!(err(&bytes), E32Error::Reloc { .. }));
}

#[test]
fn a_relocation_count_mismatch_is_named() {
    let mut bytes = demo().build();
    let rel = get(&bytes, 112) as usize;
    put(&mut bytes, rel + 4, 7);
    assert!(matches!(
        err(&bytes),
        E32Error::RelocCount {
            stored: 7,
            found: 3,
            ..
        }
    ));
}

#[test]
fn an_unknown_relocation_type_is_named() {
    let mut bytes = demo().build();
    let rel = get(&bytes, 112) as usize;
    bytes[rel + 17] = 0x70;
    assert!(matches!(err(&bytes), E32Error::RelocType { kind: 7, .. }));
}

#[test]
fn a_relocation_past_its_section_data_is_named() {
    let mut b = demo();
    b.data_relocs = vec![0x8];
    let mut bytes = b.build();
    let rel = get(&bytes, 116) as usize;
    bytes[rel + 16] = 0x0A;
    assert!(matches!(err(&bytes), E32Error::RelocTarget { .. }));
}

#[test]
fn text_and_data_relocation_kinds_are_read() {
    let mut bytes = demo().build();
    let rel = get(&bytes, 112) as usize;
    bytes[rel + 17] = 0x10;
    bytes[rel + 19] = 0x20;
    let img = E32Image::parse(&bytes).expect("parses");
    assert_eq!(img.code_relocs[0].kind, RelocKind::Text);
    assert_eq!(img.code_relocs[1].kind, RelocKind::Data);
}

#[test]
fn an_iat_that_disagrees_with_the_imports_is_reported() {
    let mut bytes = demo().build();
    let text = get(&bytes, 96) as usize;
    put(&mut bytes, HEADER_SIZE + text, 99);
    let bytes = fix_code_checksum(bytes);
    let img = E32Image::parse(&bytes).expect("parses");
    assert!(matches!(img.check_iat(), Err(E32Error::Iat { .. })));
}

#[test]
fn every_truncation_is_an_error_never_a_panic() {
    let bytes = demo().build();
    for n in 0..bytes.len() {
        let _ = E32Image::parse(&bytes[..n]);
    }
    for i in 0..bytes.len() {
        let mut b = bytes.clone();
        b[i] ^= 0xFF;
        let _ = E32Image::parse(&b);
    }
}

#[test]
fn eka2_images_are_recognised_and_refused_by_name() {
    let eka1 = demo().build();
    assert_eq!(HeaderFormat::detect(&eka1), Some(HeaderFormat::Eka1));
    assert_eq!(HeaderFormat::detect(&eka1[..64]), None);
    for (bits, format) in [(1u32, HeaderFormat::Eka2J), (2, HeaderFormat::Eka2V)] {
        let mut b = demo();
        b.flags |= bits << 24;
        let bytes = b.build();
        assert_eq!(HeaderFormat::detect(&bytes), Some(format));
        assert_eq!(err(&bytes), E32Error::UnsupportedEka2 { format });
    }
    let mut b = demo();
    b.flags |= 7 << 24;
    assert_eq!(err(&b.build()), E32Error::UnknownFormat { bits: 7 });
}
