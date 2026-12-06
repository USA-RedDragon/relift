#![allow(clippy::chunks_exact_to_as_chunks)]
use relift_wiiu_formats::reloc::*;
use relift_wiiu_formats::synth::{self, Rel, Spec};
use relift_wiiu_formats::{Error, Rpx};

const HELLO: &[u8] = include_bytes!("fixture/hello.rpx");

fn be(d: &[u8], at: usize) -> u32 {
    u32::from_be_bytes([d[at], d[at + 1], d[at + 2], d[at + 3]])
}

#[test]
fn hello_parses_with_its_sections_inflated_and_crcs_checked() {
    let r = Rpx::parse(HELLO).expect("hello.rpx");
    assert_eq!(r.entry, 0x0200_0000);
    let names: Vec<&str> = r.sections.iter().map(|s| s.name.as_str()).collect();
    for want in [
        ".text",
        ".rodata",
        ".data",
        ".bss",
        ".fexports",
        ".fimport_coreinit",
        ".dimport_coreinit",
        ".symtab",
        ".strtab",
        ".shstrtab",
    ] {
        assert!(names.contains(&want), "missing {want}: {names:?}");
    }
    let text = r.sections.iter().find(|s| s.name == ".text").unwrap();
    assert_eq!(text.addr, 0x0200_0000);
    assert!(text.data.len() > 0x7000);
    assert_eq!(text.size as usize, text.data.len());
    // Every non-empty code word is a plausible PowerPC instruction word:
    // the primary opcode is never 0 (illegal) in a compiler's output.
    let zero_primary = text.data.chunks_exact(4).filter(|w| w[0] >> 2 == 0).count();
    assert!(
        zero_primary * 20 < text.data.len() / 4,
        "{zero_primary} words with opcode 0"
    );
    assert_eq!(r.crcs.len(), r.sections.len());
    let fi = r.file_info.as_ref().expect("file info");
    assert_eq!(fi.version(), 0xCAFE_0402);
    assert!(fi.text_size() >= text.size);
    assert!(fi.stack_size() > 0 || fi.load_size() > 0);
}

#[test]
fn hello_imports_and_exports() {
    let r = Rpx::parse(HELLO).unwrap();
    assert_eq!(r.exports.len(), 1);
    assert_eq!(r.exports[0].name, "__preinit_user");
    assert_eq!(r.exports[0].addr, 0x0200_032c);
    assert!(r.exports[0].func && !r.exports[0].tls);
    let find = |m: &str, n: &str| r.imports.iter().find(|i| i.module == m && i.name == n);
    assert!(find("coreinit", "OSScreenInit").is_some_and(|i| i.func));
    assert!(
        find("proc_ui", "ProcUIProcessMessages").is_some()
            || r.imports.iter().any(|i| i.module == "proc_ui")
    );
    assert!(r.imports.iter().any(|i| i.module == "sysapp"));
    assert!(r.imports.iter().any(|i| i.module == "coreinit" && !i.func));
    for i in &r.imports {
        assert_eq!(r.symbols[i.symbol as usize].name, i.name);
    }
}

#[test]
fn hello_loads_and_imports_get_their_resolved_addresses() {
    let r = Rpx::parse(HELLO).unwrap();
    let mut n = 0u32;
    let img = r
        .load(&mut |_| {
            n += 1;
            0x0100_0000 + 16 * n
        })
        .expect("load");
    assert_eq!(img.imports.len(), r.imports.len());
    let text = img.segments.iter().find(|s| s.name == ".text").unwrap();
    assert!(text.exec && !text.write);
    // Code reaches imports through address pairs (`lis` then a load or
    // `addi`): each import's address halves are in the code as HA and LO.
    let mut used = std::collections::HashSet::new();
    let words: Vec<u32> = text
        .data
        .chunks_exact(4)
        .map(|w| u32::from_be_bytes([w[0], w[1], w[2], w[3]]))
        .collect();
    for (_, a) in &img.imports {
        let ha = ((a + 0x8000) >> 16) & 0xFFFF;
        let lo = a & 0xFFFF;
        let has = |op: u32, imm: u32| words.iter().any(|w| w >> 26 == op && w & 0xFFFF == imm);
        if has(15, ha) && (has(32, lo) || has(14, lo)) {
            used.insert(*a);
        }
    }
    assert!(
        used.len() >= 5,
        "only {} imports are referenced by address pairs",
        used.len()
    );
    // Calls to defined functions are `bl` with the displacement filled in.
    assert!(
        words
            .iter()
            .filter(|w| *w >> 26 == 18 && *w & 3 == 1)
            .count()
            > 100
    );
    let data = img.segments.iter().find(|s| s.name == ".data").unwrap();
    assert!(data.write);
    let bss = img.segments.iter().find(|s| s.name == ".bss").unwrap();
    assert!(bss.data.iter().all(|&b| b == 0) && !bss.data.is_empty());
    for pair in img.segments.windows(2) {
        assert!(pair[0].addr <= pair[1].addr);
    }
}

#[test]
fn stored_sections_are_smaller_than_inflated() {
    let r = Rpx::parse(HELLO).unwrap();
    let inflated: usize = r.sections.iter().map(|s| s.data.len()).sum();
    assert!(inflated > HELLO.len(), "{inflated} <= {}", HELLO.len());
}

fn spec() -> Spec {
    let mut text = Vec::new();
    for w in [
        0x4800_0001u32,
        0x4182_0000,
        0x3860_0000,
        0x6000_0000,
        0x3C60_0000,
        0x3863_0000,
        0x8062_0000,
    ] {
        text.extend(w.to_be_bytes());
    }
    Spec {
        text,
        data: vec![0; 16],
        imports: vec!["OSReport".into(), "OSFatal".into()],
        ..Spec::default()
    }
}

fn rel(at: u32, kind: u32, sym: u32, addend: i32) -> Rel {
    Rel {
        at,
        kind,
        sym,
        addend,
    }
}

#[test]
fn synth_round_trips_sections_and_imports() {
    let r = Rpx::parse(&synth::build(&spec())).unwrap();
    assert_eq!(r.sections[1].name, ".text");
    assert_eq!(r.sections[1].data.len(), 28);
    let got: Vec<(&str, &str)> = r
        .imports
        .iter()
        .map(|i| (i.module.as_str(), i.name.as_str()))
        .collect();
    assert_eq!(got, [("coreinit", "OSReport"), ("coreinit", "OSFatal")]);
}

#[test]
fn relocation_kinds_write_the_right_bits() {
    let mut s = spec();
    s.text_rels = vec![
        rel(0x0200_0000, R_PPC_REL24, 1, 0),          // bl OSReport
        rel(0x0200_0004, R_PPC_REL14, 2, 0),          // beq OSFatal
        rel(0x0200_000A, R_PPC_ADDR16_LO, 2, 0),      // li-like immediate, low half
        rel(0x0200_0012, R_PPC_ADDR16_HA, 1, 0x8000), // lis, high adjusted
        rel(0x0200_0016, R_PPC_ADDR16_LO, 1, 0x8000), // addi, low half
    ];
    s.data_rels = vec![
        rel(0x1000_0000, R_PPC_ADDR32, 1, 4),
        rel(0x1000_0004, R_PPC_REL32, 2, 0),
    ];
    let r = Rpx::parse(&synth::build(&s)).unwrap();
    let img = r
        .load(&mut |i| {
            if i.name == "OSReport" {
                0x0201_0000
            } else {
                0x0200_0100
            }
        })
        .unwrap();
    let t = &img
        .segments
        .iter()
        .find(|x| x.name == ".text")
        .unwrap()
        .data;
    assert_eq!(be(t, 0), 0x4800_0000 | 0x0001_0000 | 1);
    assert_eq!(be(t, 4), 0x4182_0000 | (0x0100 - 4));
    assert_eq!(be(t, 8), 0x3860_0100);
    // 0x0201_0000 + 0x8000 = 0x0201_8000: low half 0x8000, so HA = 0x0202.
    assert_eq!(be(t, 16), 0x3C60_0202);
    assert_eq!(be(t, 20), 0x3863_8000);
    let d = &img
        .segments
        .iter()
        .find(|x| x.name == ".data")
        .unwrap()
        .data;
    assert_eq!(be(d, 0), 0x0201_0004);
    assert_eq!(be(d, 4), 0x0200_0100u32.wrapping_sub(0x1000_0004));
}

#[test]
fn out_of_reach_branch_is_an_error() {
    let mut s = spec();
    s.text_rels = vec![rel(0x0200_0000, R_PPC_REL24, 1, 0)];
    let r = Rpx::parse(&synth::build(&s)).unwrap();
    let e = r.load(&mut |_| 0x8000_0000).unwrap_err();
    assert!(
        matches!(
            e,
            Error::Reloc {
                at: 0x0200_0000,
                kind: R_PPC_REL24,
                ..
            }
        ),
        "{e}"
    );
}

#[test]
fn unsupported_and_misplaced_relocations_are_errors() {
    let mut s = spec();
    s.text_rels = vec![rel(0x0200_0000, 99, 1, 0)];
    let r = Rpx::parse(&synth::build(&s)).unwrap();
    assert!(matches!(
        r.load(&mut |_| 0).unwrap_err(),
        Error::Reloc { kind: 99, .. }
    ));
    s.text_rels = vec![rel(0x0200_1000, R_PPC_ADDR32, 1, 0)];
    let r = Rpx::parse(&synth::build(&s)).unwrap();
    assert!(matches!(
        r.load(&mut |_| 0).unwrap_err(),
        Error::Reloc { .. }
    ));
}

#[test]
fn thread_local_relocations_are_deferred() {
    let mut s = spec();
    s.data_rels = vec![
        rel(0x1000_0000, R_PPC_DTPMOD32, 1, 0),
        rel(0x1000_0004, R_PPC_DTPREL32, 1, 8),
    ];
    let r = Rpx::parse(&synth::build(&s)).unwrap();
    let img = r.load(&mut |_| 0).unwrap();
    assert_eq!(
        img.deferred,
        [
            (0x1000_0000, R_PPC_DTPMOD32, 1, 0),
            (0x1000_0004, R_PPC_DTPREL32, 1, 8)
        ]
    );
}

#[test]
fn a_bad_crc_is_refused() {
    let mut s = spec();
    s.corrupt_crc = true;
    assert!(matches!(
        Rpx::parse(&synth::build(&s)).unwrap_err(),
        Error::Crc { section: 1, .. }
    ));
}

#[test]
fn not_an_rpx_is_refused() {
    assert!(matches!(
        Rpx::parse(b"MZ").unwrap_err(),
        Error::Range { .. }
    ));
    assert!(matches!(
        Rpx::parse(&[0u8; 64]).unwrap_err(),
        Error::Format(_)
    ));
    let mut b = HELLO.to_vec();
    b[7] = 0;
    assert!(matches!(Rpx::parse(&b).unwrap_err(), Error::Format(_)));
    b = HELLO.to_vec();
    b.truncate(HELLO.len() / 2);
    assert!(Rpx::parse(&b).is_err());
}

#[test]
fn a_damaged_deflate_stream_is_refused() {
    let mut b = HELLO.to_vec();
    // First section's stored bytes start at 0x2c4b (4-byte size then zlib).
    for k in 0..16 {
        b[0x2c4b + 8 + k] ^= 0x5A;
    }
    assert!(matches!(
        Rpx::parse(&b).unwrap_err(),
        Error::Inflate { section: 1, .. } | Error::Crc { .. }
    ));
}
