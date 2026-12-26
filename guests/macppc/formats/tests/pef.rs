//! The PEF reader against synthetic containers.

use relift_macppc_formats::pef::hash::{hash_index, hash_word};
use relift_macppc_formats::pef::loader::{SECTION_ABSOLUTE, SECTION_REEXPORT, SymbolClass};
use relift_macppc_formats::pef::pidata::{self, Op as Pi};
use relift_macppc_formats::pef::reloc::{self, Context, Fixup, Op, Target};
use relift_macppc_formats::pef::{Architecture, Container, SectionKind, ShareKind};
use relift_macppc_formats::synth::{self, Library, Loader, Section, pi};
use relift_macppc_formats::{Error, Kind};

fn sample_loader() -> Loader {
    Loader {
        main: Some((1, 0x10)),
        init: Some((1, 0x18)),
        term: None,
        libraries: vec![
            Library {
                name: "InterfaceLib",
                options: 0,
                symbols: vec![(2, "NewPtr"), (2, "DisposePtr"), (1, "qd")],
            },
            Library {
                name: "WeakLib",
                options: 0xC0,
                symbols: vec![(0x82, "Optional")],
            },
        ],
        relocs: vec![(1, vec![0x0002, 0x6000, 0x4A01])],
        exports: vec![
            ("main", 2, 1, 0x10),
            ("__initialize", 2, 1, 0x18),
            ("gCounter", 1, 1, 0x20),
            ("kAbsolute", 1, SECTION_ABSOLUTE, 0xDEAD_0000),
            ("ReNewPtr", 2, SECTION_REEXPORT, 0),
        ],
        hash_power: 2,
    }
}

fn sample() -> Vec<u8> {
    synth::pef(
        b"pwpc",
        &[Section::code(64), Section::data(vec![0; 0x40], 0x20)],
        Some(&sample_loader()),
    )
}

#[test]
fn the_container_header_decodes() {
    let b = sample();
    assert_eq!(Kind::detect(&b), Some(Kind::Pef));
    let c = Container::parse(&b).expect("a container");
    assert_eq!(c.header.architecture, Architecture::PowerPc);
    assert_eq!(c.header.format_version, 1);
    assert_eq!(c.header.date_time_stamp, 0xB5A2_1C00);
    assert_eq!(c.header.old_def_version, 0x0100_0000);
    assert_eq!(c.header.current_version, 0x0100_8000);
    assert_eq!(c.header.section_count, 3);
    assert_eq!(c.header.inst_section_count, 2);
}

#[test]
fn a_cfm68k_container_names_its_architecture() {
    let b = synth::pef(b"m68k", &[Section::code(16)], None);
    let c = Container::parse(&b).expect("a container");
    assert_eq!(c.header.architecture, Architecture::M68k);
    assert_eq!(c.header.architecture.tag(), *b"m68k");
}

#[test]
fn sections_and_their_names_decode() {
    let b = sample();
    let c = Container::parse(&b).expect("a container");
    let s = &c.sections;
    assert_eq!(s[0].name.as_deref(), Some("code"));
    assert_eq!(s[0].kind, SectionKind::Code);
    assert_eq!(s[0].share, ShareKind::Global);
    assert_eq!(s[0].packed_size, 64);
    assert_eq!(s[0].container_offset % 16, 0);
    assert_eq!(s[1].kind, SectionKind::UnpackedData);
    assert_eq!(s[1].share, ShareKind::Process);
    assert_eq!((s[1].unpacked_size, s[1].total_size), (0x40, 0x60));
    assert_eq!(s[2].kind, SectionKind::Loader);
    assert!(!s[2].kind.instantiated());
    assert_eq!(c.loader_index(), Some(2));
    assert_eq!(c.raw(&b, 0).unwrap()[..3], [0, 1, 2]);
    let d = c.instantiate(&b, 1).expect("an instance");
    assert_eq!(d.len(), 0x60);
}

#[test]
fn every_section_kind_has_its_name() {
    let names: Vec<&str> = (0..=9).map(|k| SectionKind::from_byte(k).name()).collect();
    assert_eq!(
        names,
        [
            "code",
            "unpackedData",
            "patternInitData",
            "constant",
            "loader",
            "debug",
            "executableData",
            "exception",
            "traceback",
            "unknown"
        ]
    );
}

#[test]
fn an_unnamed_section_has_no_name() {
    let mut s = Section::code(8);
    s.name = None;
    let b = synth::pef(b"pwpc", &[s], None);
    let c = Container::parse(&b).expect("a container");
    assert_eq!(c.sections[0].name, None);
    assert_eq!(c.sections[0].name_offset, -1);
}

#[test]
fn bad_containers_are_refused() {
    assert_eq!(Container::parse(&[]), Err(Error::Empty));
    assert!(matches!(
        Container::parse(b"Joy!pefX0000"),
        Err(Error::Unsupported(_))
    ));
    let mut b = sample();
    b[15] = 2;
    assert!(matches!(Container::parse(&b), Err(Error::Unsupported(_))));
    let mut b = sample();
    b.truncate(200);
    assert!(matches!(Container::parse(&b), Err(Error::Truncated(_))));
}

#[test]
fn pidata_runs_every_opcode() {
    let mut prog = Vec::new();
    prog.extend(pi(0, 3, &[], &[]));
    prog.extend(pi(1, 2, &[], &[0xAA, 0xBB]));
    prog.extend(pi(2, 2, &[2], &[1, 2]));
    prog.extend(pi(3, 1, &[2, 2], &[0xCC, 7, 8, 9, 10]));
    prog.extend(pi(4, 2, &[1, 2], &[5, 6]));
    let ops = pidata::decode(&prog).expect("a program");
    assert_eq!(
        ops.iter().map(Pi::name).collect::<Vec<_>>(),
        [
            "zero",
            "blockCopy",
            "repeatedBlock",
            "interleaveRepeatBlockWithBlockCopy",
            "interleaveRepeatBlockWithZero"
        ]
    );
    let out = pidata::unpack(&prog, 64).expect("unpacked");
    assert_eq!(
        out,
        [
            0, 0, 0, 0xAA, 0xBB, 1, 2, 1, 2, 1, 2, 0xCC, 7, 8, 0xCC, 9, 10, 0xCC, 0, 0, 5, 0, 0, 6,
            0, 0
        ]
    );
}

#[test]
fn pidata_takes_long_counts_as_arguments() {
    let prog = pi(0, 300, &[], &[]);
    assert_eq!(prog, [0x00, 0x82, 0x2C]);
    assert_eq!(pidata::unpack(&prog, 300).unwrap(), vec![0; 300]);
    let prog = pi(2, 1, &[199], &[9]);
    assert_eq!(pidata::unpack(&prog, 200).unwrap(), vec![9; 200]);
}

#[test]
fn pidata_refuses_bad_programs() {
    assert!(matches!(
        pidata::decode(&[0xA1]),
        Err(Error::Unsupported(_))
    ));
    assert!(matches!(
        pidata::decode(&[0x23, 1]),
        Err(Error::Truncated(_))
    ));
    assert!(matches!(
        pidata::decode(&[0x00, 0x80, 0x80, 0x80, 0x80, 0x80, 1]),
        Err(Error::Malformed(_))
    ));
    assert!(matches!(
        pidata::unpack(&pi(0, 10, &[], &[]), 9),
        Err(Error::Malformed(_))
    ));
}

#[test]
fn a_pattern_section_instantiates_with_its_zero_tail() {
    let prog = [pi(1, 4, &[], b"ABCD"), pi(0, 4, &[], &[])].concat();
    let b = synth::pef(b"pwpc", &[Section::pattern(prog, 8, 8)], None);
    let c = Container::parse(&b).expect("a container");
    assert_eq!(c.sections[0].kind, SectionKind::PatternData);
    let d = c.instantiate(&b, 0).expect("an instance");
    assert_eq!(d, b"ABCD\0\0\0\0\0\0\0\0\0\0\0\0");
    let prog = pi(1, 4, &[], b"ABCD");
    let b = synth::pef(b"pwpc", &[Section::pattern(prog, 8, 0)], None);
    let c = Container::parse(&b).unwrap();
    assert!(matches!(c.instantiate(&b, 0), Err(Error::Malformed(_))));
}

#[test]
fn the_loader_header_decodes() {
    let b = sample();
    let l = Container::parse(&b).unwrap().loader(&b).expect("a loader");
    let h = &l.header;
    assert_eq!((h.main_section, h.main_offset), (1, 0x10));
    assert_eq!((h.init_section, h.init_offset), (1, 0x18));
    assert_eq!(h.term_section, -1);
    assert_eq!(h.imported_library_count, 2);
    assert_eq!(h.total_imported_symbol_count, 4);
    assert_eq!(h.reloc_section_count, 1);
    assert_eq!(h.export_hash_table_power, 2);
    assert_eq!(h.exported_symbol_count, 5);
}

#[test]
fn imported_libraries_and_symbols_decode() {
    let b = sample();
    let l = Container::parse(&b).unwrap().loader(&b).unwrap();
    assert_eq!(l.libraries[0].name, "InterfaceLib");
    assert_eq!(l.libraries[0].symbol_count, 3);
    assert!(!l.libraries[0].weak && !l.libraries[0].init_before);
    assert_eq!(l.libraries[1].name, "WeakLib");
    assert_eq!(l.libraries[1].first_symbol, 3);
    assert!(l.libraries[1].weak && l.libraries[1].init_before);
    let names: Vec<_> = l.imports.iter().map(|s| s.name.as_str()).collect();
    assert_eq!(names, ["NewPtr", "DisposePtr", "qd", "Optional"]);
    assert_eq!(l.imports[0].class, SymbolClass::TVector);
    assert_eq!(l.imports[2].class, SymbolClass::Data);
    assert!(l.imports[3].weak && !l.imports[0].weak);
    assert_eq!(l.library_of(2), Some(0));
    assert_eq!(l.library_of(3), Some(1));
    assert_eq!(l.library_of(4), None);
}

#[test]
fn symbol_classes_have_their_names() {
    let names: Vec<_> = (0..6).map(|c| SymbolClass::from_byte(c).name()).collect();
    assert_eq!(names, ["code", "data", "tvector", "toc", "glue", "unknown"]);
}

#[test]
fn the_hash_word_matches_the_spec_function() {
    assert_eq!(hash_word(b""), 0);
    assert_eq!(hash_word(b"a"), 0x0001_0061);
    assert_eq!(hash_word(b"ab"), 0x0002_00a0);
    assert_eq!(hash_word(b"ab\0cd"), hash_word(b"ab"));
    assert_eq!(hash_word(b"main") >> 16, 4);
    assert_eq!(
        hash_index(0x0001_0061, 2),
        (0x0001_0061 ^ (0x0001_0061 >> 2)) & 3
    );
    assert_eq!(hash_index(0x1234_5678, 0), 0);
}

#[test]
fn exports_are_found_through_the_hash_table() {
    let b = sample();
    let l = Container::parse(&b).unwrap().loader(&b).unwrap();
    assert_eq!(l.hash_slots.len(), 4);
    assert_eq!(l.exports.len(), 5);
    assert!(l.hash_consistent());
    let m = l.lookup("main").expect("main");
    assert_eq!(
        (m.section, m.value, m.class),
        (1, 0x10, SymbolClass::TVector)
    );
    assert_eq!(l.lookup("gCounter").unwrap().class, SymbolClass::Data);
    assert_eq!(l.lookup("kAbsolute").unwrap().section, SECTION_ABSOLUTE);
    assert_eq!(l.lookup("ReNewPtr").unwrap().section, SECTION_REEXPORT);
    assert!(l.lookup("missing").is_none());
    assert!(l.lookup("mai").is_none());
}

#[test]
fn a_broken_hash_chain_is_refused() {
    let mut b = sample();
    let c = Container::parse(&b).unwrap();
    let ls = &c.sections[2];
    let at = ls.container_offset as usize;
    let hash = u32::from_be_bytes(b[at + 44..at + 48].try_into().unwrap()) as usize;
    b[at + hash..at + hash + 4].copy_from_slice(&((9u32 << 18) | 3).to_be_bytes());
    assert!(matches!(c.loader(&b), Err(Error::Malformed(_))));
}

fn cx(size: u32) -> Context {
    Context {
        section_size: size,
        section_count: 3,
        inst_section_count: 2,
        import_count: 4,
    }
}

fn run(blocks: &[u16], size: u32) -> Result<Vec<Fixup>, Error> {
    let bytes: Vec<u8> = blocks.iter().flat_map(|b| b.to_be_bytes()).collect();
    reloc::run(&reloc::decode(&bytes)?, &cx(size))
}

fn at(f: &[Fixup]) -> Vec<(u32, Target)> {
    f.iter().map(|f| (f.offset, f.target)).collect()
}

#[test]
fn every_relocation_opcode_decodes() {
    let blocks: [u16; 23] = [
        0x0042, 0x4000, 0x4201, 0x4400, 0x4600, 0x4800, 0x4A02, 0x6005, 0x6201, 0x6400, 0x6602,
        0x8003, 0x9102, 0xA001, 0x0002, 0xA400, 0x0003, 0xB040, 0x0004, 0xB441, 0x0001, 0xB400,
        0x0000,
    ];
    let bytes: Vec<u8> = blocks.iter().flat_map(|b| b.to_be_bytes()).collect();
    let ins = reloc::decode(&bytes).expect("decoded");
    let names: Vec<_> = ins.iter().map(|i| i.op.name()).collect();
    assert_eq!(
        names,
        [
            "RelocBySectDWithSkip",
            "RelocBySectC",
            "RelocBySectD",
            "RelocTVector12",
            "RelocTVector8",
            "RelocVTable8",
            "RelocImportRun",
            "RelocSmByImport",
            "RelocSmSetSectC",
            "RelocSmSetSectD",
            "RelocSmBySection",
            "RelocIncrPosition",
            "RelocSmRepeat",
            "RelocSetPosition",
            "RelocLgByImport",
            "RelocLgRepeat",
            "RelocLgSetSectC",
            "RelocLgBySection",
        ]
    );
    assert_eq!(ins[0].op, Op::BySectDWithSkip { skip: 1, count: 2 });
    assert_eq!(ins[2].op, Op::BySectD { run: 2 });
    assert_eq!(ins[6].op, Op::ImportRun { run: 3 });
    assert_eq!(ins[7].op, Op::SmByImport { index: 5 });
    assert_eq!(ins[11].op, Op::IncrPosition { bytes: 4 });
    assert_eq!(
        ins[12].op,
        Op::SmRepeat {
            blocks: 2,
            times: 3
        }
    );
    assert_eq!(
        ins[13].op,
        Op::SetPosition {
            offset: 0x0001_0002
        }
    );
    assert_eq!((ins[13].block, ins[13].blocks), (13, 2));
    assert_eq!(ins[14].op, Op::LgByImport { index: 3 });
    assert_eq!(
        ins[15].op,
        Op::LgRepeat {
            blocks: 2,
            times: 4
        }
    );
    assert_eq!(ins[16].op, Op::LgSetSectC { index: 0x1_0001 });
    assert_eq!(ins[17].op, Op::LgBySection { index: 0 });
    let set_d = reloc::decode(&[0xB4, 0x80, 0, 1]).unwrap();
    assert_eq!(set_d[0].op, Op::LgSetSectD { index: 1 });
}

#[test]
fn unknown_relocation_opcodes_are_refused() {
    for bad in [
        [0xE0u8, 0x00],
        [0x4C, 0x00],
        [0x68, 0x00],
        [0xA8, 0x00],
        [0xB5, 0x00],
    ] {
        let r = reloc::decode(&[bad[0], bad[1], 0, 0]);
        assert!(matches!(r, Err(Error::Unsupported(_))), "{bad:x?}: {r:?}");
    }
    assert!(matches!(
        reloc::decode(&[0xA0, 0]),
        Err(Error::Truncated(_))
    ));
    assert!(matches!(reloc::decode(&[0]), Err(Error::Malformed(_))));
}

#[test]
fn section_relocations_run_to_fixups() {
    let f = run(&[0x0042, 0x4000, 0x4201], 64).unwrap();
    assert_eq!(
        at(&f),
        [
            (4, Target::Section(1)),
            (8, Target::Section(1)),
            (12, Target::Section(0)),
            (16, Target::Section(1)),
            (20, Target::Section(1)),
        ]
    );
}

#[test]
fn transition_vectors_and_vtables_relocate_their_words() {
    let f = run(&[0x4400, 0x4600, 0x4800], 64).unwrap();
    assert_eq!(
        at(&f),
        [
            (0, Target::Section(0)),
            (4, Target::Section(1)),
            (12, Target::Section(0)),
            (16, Target::Section(1)),
            (20, Target::Section(1)),
        ]
    );
}

#[test]
fn imports_relocate_in_order() {
    let f = run(&[0x6002, 0x4A00, 0xA400, 0x0000, 0x4A00], 64).unwrap();
    assert_eq!(
        at(&f),
        [
            (0, Target::Import(2)),
            (4, Target::Import(3)),
            (8, Target::Import(0)),
            (12, Target::Import(1)),
        ]
    );
    assert!(matches!(run(&[0x6004], 64), Err(Error::Malformed(_))));
}

#[test]
fn set_sections_change_later_relocations() {
    let f = run(
        &[
            0x6202, 0x4000, 0x6400, 0x4200, 0x6601, 0xB440, 0x0002, 0x4000,
        ],
        64,
    )
    .unwrap();
    assert_eq!(
        at(&f),
        [
            (0, Target::Section(2)),
            (4, Target::Section(0)),
            (8, Target::Section(1)),
            (12, Target::Section(2)),
        ]
    );
    assert!(matches!(run(&[0x6203], 64), Err(Error::Malformed(_))));
}

#[test]
fn positions_move_the_relocation_address() {
    let f = run(&[0x8007, 0x4000, 0xA000, 0x0020, 0x4000], 64).unwrap();
    assert_eq!(
        at(&f),
        [(8, Target::Section(0)), (0x20, Target::Section(0))]
    );
}

#[test]
fn repeats_run_the_preceding_blocks_again() {
    let f = run(&[0x4000, 0x8003, 0x9101], 64).unwrap();
    assert_eq!(
        at(&f).iter().map(|(o, _)| *o).collect::<Vec<_>>(),
        [0, 8, 16]
    );
    let f = run(&[0x4000, 0x8003, 0xB040, 0x0003], 64).unwrap();
    assert_eq!(f.len(), 4);
    assert_eq!(f[3].offset, 24);
}

#[test]
fn bad_repeats_and_runs_are_refused() {
    assert!(matches!(run(&[0x9100], 64), Err(Error::Malformed(_))));
    assert!(matches!(
        run(&[0xA000, 0x0000, 0x9000], 64),
        Err(Error::Malformed(_))
    ));
    assert!(matches!(run(&[0x4003], 8), Err(Error::Malformed(_))));
}

#[test]
fn a_cleared_section_variable_relocates_by_zero() {
    let bytes = 0x4000u16.to_be_bytes();
    let ins = reloc::decode(&bytes).unwrap();
    let c = Context {
        section_size: 8,
        section_count: 1,
        inst_section_count: 0,
        import_count: 0,
    };
    assert_eq!(reloc::run(&ins, &c).unwrap()[0].target, Target::Zero);
}

#[test]
fn fixups_apply_to_section_bytes() {
    let f = run(&[0x6000, 0x4000], 8).unwrap();
    let mut data = vec![0, 0, 0, 4, 0, 0, 0, 8];
    reloc::apply(&mut data, &f, |s| 0x1000 * (s + 1), |i| 0x8000_0000 + i).unwrap();
    assert_eq!(data, [0x80, 0, 0, 4, 0, 0, 0x10, 8]);
}

#[test]
fn the_loader_relocations_run_on_the_data_section() {
    let b = sample();
    let c = Container::parse(&b).unwrap();
    let l = c.loader(&b).unwrap();
    assert_eq!(l.reloc_headers[0].section, 1);
    assert_eq!(l.reloc_headers[0].reloc_count, 3);
    let ins = l.relocations(0).unwrap();
    let cx = Context {
        section_size: c.sections[1].total_size,
        section_count: u32::from(c.header.section_count),
        inst_section_count: u32::from(c.header.inst_section_count),
        import_count: l.header.total_imported_symbol_count,
    };
    let f = reloc::run(&ins, &cx).unwrap();
    assert_eq!(
        at(&f),
        [
            (0, Target::Section(1)),
            (4, Target::Section(1)),
            (8, Target::Import(0)),
            (12, Target::Import(1)),
            (16, Target::Import(2)),
        ]
    );
}
