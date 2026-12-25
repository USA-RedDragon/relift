//! The PSP readers over fixtures built in this file; no game data is used.

use std::io::Cursor;

use relift_psp_formats::pbp::Part;
use relift_psp_formats::reloc::{Reloc, RelocKind};
use relift_psp_formats::{DirTree, Elf, Error, Iso, Kind, Pbp, Sfo, Tree, Value};

fn p16(v: &mut Vec<u8>, x: u16) {
    v.extend_from_slice(&x.to_le_bytes());
}

fn p32(v: &mut Vec<u8>, x: u32) {
    v.extend_from_slice(&x.to_le_bytes());
}

fn put(v: &mut [u8], at: usize, x: u32) {
    v[at..at + 4].copy_from_slice(&x.to_le_bytes());
}

const SEG: usize = 0x100;
const INFO: usize = 0x20;

fn segment(base: u32) -> Vec<u8> {
    let mut s = vec![0u8; SEG];
    put(&mut s, 0x00, 0x3c02_0000);
    put(&mut s, 0x04, 0x2442_0010);
    put(&mut s, 0x08, 0x0c00_0000 | (0x20 >> 2));
    put(&mut s, 0x0c, 0x40);
    for at in [0x10, 0x18] {
        put(&mut s, at, 0x03e0_0008);
    }
    let mut info = Vec::new();
    p16(&mut info, 0x0001);
    info.extend_from_slice(&[1, 1]);
    let mut name = b"test_mod".to_vec();
    name.resize(28, 0);
    info.extend_from_slice(&name);
    for w in [
        0x1234u32,
        base + 0x60,
        base + 0x70,
        base + 0x70,
        base + 0x84,
    ] {
        p32(&mut info, w);
    }
    s[INFO..INFO + 52].copy_from_slice(&info);
    let mut export = Vec::new();
    for w in [0, 0x0001_0000 | 0x0001, 0x0001_0004 << 8, base + 0xa0] {
        p32(&mut export, w);
    }
    export[8..12].copy_from_slice(&[4, 0, 1, 0]);
    s[0x60..0x70].copy_from_slice(&export);
    let mut import = Vec::new();
    for w in [base + 0xc0, 0x0001_0001, 0, base + 0xd0, base + 0x10] {
        p32(&mut import, w);
    }
    import[4..8].copy_from_slice(&[1, 0, 1, 0]);
    import[8..12].copy_from_slice(&[5, 0, 2, 0]);
    s[0x70..0x84].copy_from_slice(&import);
    put(&mut s, 0xa0, 0xd632_acdb);
    put(&mut s, 0xa4, base + 0x04);
    s[0xc0..0xc8].copy_from_slice(b"SceTest\0");
    put(&mut s, 0xd0, 0x1111_1111);
    put(&mut s, 0xd4, 0x2222_2222);
    s
}

struct Build {
    exec_base: Option<u32>,
    sections: Vec<(&'static str, u32, Vec<u8>)>,
    reloc_program: Option<Vec<u8>>,
    paddr_info: bool,
}

fn build(b: &Build) -> Vec<u8> {
    let base = b.exec_base.unwrap_or(0);
    let seg = segment(base);
    let nph = 1 + usize::from(b.reloc_program.is_some());
    let mut out = vec![0u8; 52 + 32 * nph];
    out.resize(SEG, 0);
    out.extend_from_slice(&seg);
    let prog_off = out.len();
    if let Some(p) = &b.reloc_program {
        out.extend_from_slice(p);
    }
    let mut ph = Vec::new();
    for w in [
        1,
        SEG as u32,
        base,
        if b.paddr_info { (SEG + INFO) as u32 } else { 0 },
        SEG as u32,
        SEG as u32 + 0x20,
        5,
        0x10,
    ] {
        p32(&mut ph, w);
    }
    if let Some(p) = &b.reloc_program {
        for w in [0x7000_00a1, prog_off as u32, 0, 0, p.len() as u32, 0, 4, 4] {
            p32(&mut ph, w);
        }
    }
    out[52..52 + ph.len()].copy_from_slice(&ph);
    let mut names = vec![0u8];
    let mut sh = vec![0u8; 40];
    let mut entries = Vec::new();
    for (name, kind, data) in &b.sections {
        let name_off = names.len() as u32;
        names.extend_from_slice(name.as_bytes());
        names.push(0);
        let off = out.len() as u32;
        out.extend_from_slice(data);
        entries.push((name_off, *kind, base + INFO as u32, off, data.len() as u32));
    }
    let shstr_name = names.len() as u32;
    names.extend_from_slice(b".shstrtab\0");
    let names_off = out.len() as u32;
    out.extend_from_slice(&names);
    entries.push((shstr_name, 3, 0, names_off, names.len() as u32));
    for (n, k, a, o, s) in &entries {
        for w in [*n, *k, 0, *a, *o, *s, 0, 0, 1, 0] {
            p32(&mut sh, w);
        }
    }
    let shoff = if b.sections.is_empty() {
        0
    } else {
        out.len() as u32
    };
    let shnum = if b.sections.is_empty() {
        0
    } else {
        entries.len() as u16 + 1
    };
    if shoff != 0 {
        out.extend_from_slice(&sh);
    }
    let mut h = Vec::new();
    h.extend_from_slice(b"\x7fELF\x01\x01\x01\0\0\0\0\0\0\0\0\0");
    p16(&mut h, if b.exec_base.is_some() { 2 } else { 0xffa0 });
    p16(&mut h, 8);
    p32(&mut h, 1);
    p32(&mut h, base);
    p32(&mut h, 52);
    p32(&mut h, shoff);
    p32(&mut h, 0x1000_0000);
    p16(&mut h, 52);
    p16(&mut h, 32);
    p16(&mut h, nph as u16);
    p16(&mut h, 40);
    p16(&mut h, shnum);
    p16(&mut h, shnum.saturating_sub(1));
    out[..52].copy_from_slice(&h);
    out
}

fn rel_a(off: u32, kind: u32) -> Vec<u8> {
    let mut v = Vec::new();
    p32(&mut v, off);
    p32(&mut v, kind);
    v
}

fn type_a_sections(base: u32) -> Vec<(&'static str, u32, Vec<u8>)> {
    let mut sec = Vec::new();
    for (o, t) in [(0, 5), (4, 6), (8, 4), (0xc, 2)] {
        sec.extend(rel_a(o, t));
    }
    let seg = segment(base);
    vec![
        (".rodata.sceModuleInfo", 1, seg[INFO..INFO + 52].to_vec()),
        (".rel.text", 0x7000_00a0, sec),
    ]
}

fn type_b_program() -> Vec<u8> {
    let mut p = vec![0, 0, 3, 3];
    p.extend_from_slice(&[5, 0x00, 0x01, 0x11, 0x04]);
    p.extend_from_slice(&[6, 4, 1, 2, 3, 5]);
    for cmd in [0x0001u16, 0x0013] {
        p16(&mut p, cmd);
        if cmd == 0x0013 {
            p16(&mut p, 0x0010);
        }
    }
    for cmd in [0x0222u16, 0x0242, 0x0232] {
        p16(&mut p, cmd);
    }
    p
}

const BASE: u32 = 0x0880_8000;

fn expected_words(img: &[u8]) -> [u32; 4] {
    let w = |i: usize| u32::from_le_bytes(img[i..i + 4].try_into().unwrap());
    [w(0), w(4), w(8), w(0xc)]
}

fn check_relocated(elf: &Elf<'_>) {
    let r = elf.apply(BASE).unwrap();
    assert_eq!(r.addr, BASE);
    let [lui, addiu, jal, word] = expected_words(&r.bytes);
    assert_eq!(lui, 0x3c02_0881);
    assert_eq!(addiu, 0x2442_8010);
    assert_eq!(jal, 0x0c00_0000 | ((0x20 + BASE) >> 2 & 0x03ff_ffff));
    assert_eq!(word, 0x40 + BASE);
    assert_eq!(r.bytes.len(), 0x120);
}

#[test]
fn prx_with_sections_and_type_a_relocations() {
    let bytes = build(&Build {
        exec_base: None,
        sections: type_a_sections(0),
        reloc_program: None,
        paddr_info: true,
    });
    let elf = Elf::parse(&bytes).unwrap();
    assert_eq!(elf.kind, Kind::Prx);
    assert_eq!(elf.section(".rel.text").unwrap().size, 32);
    let rel = elf.relocations().unwrap();
    assert_eq!(rel.len(), 4);
    assert_eq!(
        rel[1],
        Reloc {
            kind: RelocKind::Lo16,
            ofs_seg: 0,
            addr_seg: 0,
            offset: 4,
            addend: None
        }
    );
    check_relocated(&elf);
}

#[test]
fn prx_with_type_b_program_and_paddr_module_info() {
    let bytes = build(&Build {
        exec_base: None,
        sections: vec![],
        reloc_program: Some(type_b_program()),
        paddr_info: true,
    });
    let elf = Elf::parse(&bytes).unwrap();
    assert!(elf.shdrs.is_empty());
    let rel = elf.relocations().unwrap();
    let kinds: Vec<_> = rel.iter().map(|r| (r.kind, r.offset)).collect();
    assert_eq!(
        kinds,
        [
            (RelocKind::Hi16, 0),
            (RelocKind::Lo16, 4),
            (RelocKind::Jump26, 8),
            (RelocKind::Word32, 0xc)
        ]
    );
    assert_eq!(rel[0].addend, Some(0x10));
    assert_eq!(elf.module_info().unwrap().name, "test_mod");
    check_relocated(&elf);
}

#[test]
fn type_b_absolute_offset() {
    let mut p = vec![0, 0, 3, 3];
    p.extend_from_slice(&[5, 0x00, 0x01, 0x01, 0x04]);
    p.extend_from_slice(&[4, 4, 2, 3]);
    p16(&mut p, 0x0004);
    p32(&mut p, 0x0c);
    p16(&mut p, 0x0022);
    let bytes = build(&Build {
        exec_base: None,
        sections: vec![],
        reloc_program: Some(p),
        paddr_info: true,
    });
    let elf = Elf::parse(&bytes).unwrap();
    let rel = elf.relocations().unwrap();
    assert_eq!(rel.len(), 1);
    assert_eq!((rel[0].kind, rel[0].offset), (RelocKind::Word32, 0x0c));
    let r = elf.apply(0x1000).unwrap();
    assert_eq!(expected_words(&r.bytes)[3], 0x1040);
}

#[test]
fn bad_type_b_programs_are_rejected() {
    for p in [
        vec![1, 0, 3, 3, 2, 0, 0, 0],
        vec![0, 0, 3, 3, 5, 0, 1, 1, 4, 3, 1, 2, 0x07, 0x00],
    ] {
        let bytes = build(&Build {
            exec_base: None,
            sections: vec![],
            reloc_program: Some(p),
            paddr_info: true,
        });
        assert!(Elf::parse(&bytes).unwrap().relocations().is_err());
    }
}

#[test]
fn module_info_exports_and_imports_by_nid() {
    let bytes = build(&Build {
        exec_base: None,
        sections: type_a_sections(0),
        reloc_program: None,
        paddr_info: true,
    });
    let elf = Elf::parse(&bytes).unwrap();
    let info = elf.module_info().unwrap();
    assert_eq!(info.name, "test_mod");
    assert_eq!(info.version, (1, 1));
    assert_eq!(info.gp, 0x1234);
    assert_eq!((info.ent_top, info.ent_end), (0x60, 0x70));
    let exports = elf.exports(&info).unwrap();
    assert_eq!(exports.len(), 1);
    assert_eq!(exports[0].library, None);
    assert_eq!(exports[0].funcs.len(), 1);
    assert_eq!(exports[0].funcs[0].nid, 0xd632_acdb);
    assert_eq!(exports[0].funcs[0].value, 0x04);
    let imports = elf.imports(&info).unwrap();
    assert_eq!(imports.len(), 1);
    assert_eq!(imports[0].library, "SceTest");
    let nids: Vec<_> = imports[0].funcs.iter().map(|f| (f.nid, f.stub)).collect();
    assert_eq!(nids, [(0x1111_1111, 0x10), (0x2222_2222, 0x18)]);
}

#[test]
fn static_exec_keeps_its_addresses() {
    let bytes = build(&Build {
        exec_base: Some(0x0880_4000),
        sections: type_a_sections(0x0880_4000),
        reloc_program: None,
        paddr_info: true,
    });
    let elf = Elf::parse(&bytes).unwrap();
    assert_eq!(elf.kind, Kind::Exec);
    assert_eq!(elf.entry, 0x0880_4000);
    let info = elf.module_info().unwrap();
    assert_eq!(info.ent_top, 0x0880_4060);
    assert_eq!(elf.imports(&info).unwrap()[0].funcs[1].stub, 0x0880_4018);
    assert_eq!(elf.apply(0).unwrap().addr, 0x0880_4000);
    assert!(matches!(elf.apply(4), Err(Error::Unsupported(_))));
}

#[test]
fn encrypted_and_wrapped_files_are_named() {
    let mut e = b"~PSP".to_vec();
    e.resize(0x150, 0);
    assert_eq!(Elf::parse(&e).unwrap_err(), Error::Encrypted);
    let mut w = b"~SCE".to_vec();
    w.resize(0x150, 0);
    assert_eq!(Elf::parse(&w).unwrap_err(), Error::SceWrapper);
    let pbp = pbp_of(&e);
    assert_eq!(
        Pbp::parse(&pbp).unwrap().check_plain(),
        Err(Error::Encrypted)
    );
    assert!(matches!(
        Elf::parse(b"\x7fELF\x01\x01\x01"),
        Err(Error::TooShort(_))
    ));
    assert!(Error::Encrypted.to_string().contains("decrypted"));
}

fn sfo() -> Vec<u8> {
    let items: [(&str, u16, Vec<u8>, usize); 4] = [
        ("CATEGORY", 0x0204, b"UG\0".to_vec(), 4),
        ("DISC_ID", 0x0204, b"ULUS00000\0".to_vec(), 16),
        ("PSP_SYSTEM_VER", 0x0204, b"6.60\0".to_vec(), 8),
        ("TITLE", 0x0204, b"Test Title\0".to_vec(), 128),
    ];
    let mut keys = Vec::new();
    let mut data = Vec::new();
    let mut index = Vec::new();
    for (k, f, d, max) in &items {
        p16(&mut index, keys.len() as u16);
        p16(&mut index, *f);
        p32(&mut index, d.len() as u32);
        p32(&mut index, *max as u32);
        p32(&mut index, data.len() as u32);
        keys.extend_from_slice(k.as_bytes());
        keys.push(0);
        data.extend_from_slice(d);
        data.resize(data.len() + max - d.len(), 0);
    }
    p16(&mut index, keys.len() as u16);
    p16(&mut index, 0x0404);
    for w in [4, 4, data.len() as u32] {
        p32(&mut index, w);
    }
    keys.extend_from_slice(b"PARENTAL_LEVEL\0");
    data.extend_from_slice(&5u32.to_le_bytes());
    let key_off = 20 + index.len();
    let key_off = key_off.next_multiple_of(4);
    let mut out = b"\0PSF".to_vec();
    p32(&mut out, 0x101);
    p32(&mut out, key_off as u32);
    p32(&mut out, (key_off + keys.len()).next_multiple_of(4) as u32);
    p32(&mut out, 5);
    out.extend_from_slice(&index);
    out.resize(key_off, 0);
    out.extend_from_slice(&keys);
    out.resize((key_off + keys.len()).next_multiple_of(4), 0);
    out.extend_from_slice(&data);
    out
}

#[test]
fn sfo_strings_and_integers() {
    let sfo = Sfo::parse(&sfo()).unwrap();
    assert_eq!(sfo.version, 0x101);
    assert_eq!(sfo.entries.len(), 5);
    assert_eq!(sfo.str("TITLE"), Some("Test Title"));
    assert_eq!(sfo.str("DISC_ID"), Some("ULUS00000"));
    assert_eq!(sfo.str("CATEGORY"), Some("UG"));
    assert_eq!(sfo.str("PSP_SYSTEM_VER"), Some("6.60"));
    assert_eq!(sfo.int("PARENTAL_LEVEL"), Some(5));
    assert_eq!(sfo.get("PARENTAL_LEVEL"), Some(&Value::Int(5)));
    assert_eq!(sfo.str("PARENTAL_LEVEL"), None);
    assert_eq!(
        Sfo::parse(b"\0PSX0000000000000000000").unwrap_err(),
        relift_sfo::Error::BadMagic("SFO")
    );
    let short = sfo_truncated();
    assert!(Sfo::parse(&short).is_err());
}

fn sfo_truncated() -> Vec<u8> {
    let mut s = sfo();
    s.truncate(s.len() - 20);
    s
}

fn pbp_of(exe: &[u8]) -> Vec<u8> {
    let sfo = sfo();
    let parts: [&[u8]; 8] = [&sfo, b"", b"", b"", b"", b"", exe, b""];
    let mut out = b"\0PBP".to_vec();
    p32(&mut out, 0x0001_0000);
    let mut at = 40u32;
    for p in &parts {
        p32(&mut out, at);
        at += p.len() as u32;
    }
    for p in &parts {
        out.extend_from_slice(p);
    }
    out
}

#[test]
fn pbp_wraps_sfo_and_executable() {
    let prx = build(&Build {
        exec_base: None,
        sections: vec![],
        reloc_program: Some(type_b_program()),
        paddr_info: true,
    });
    let bytes = pbp_of(&prx);
    let pbp = Pbp::parse(&bytes).unwrap();
    assert_eq!(pbp.version, 0x0001_0000);
    assert_eq!(pbp.offsets[0], 40);
    assert_eq!(pbp.part(Part::DataPsp), prx.as_slice());
    assert!(pbp.part(Part::Icon0).is_empty());
    assert!(pbp.part(Part::DataPsar).is_empty());
    assert_eq!(
        Sfo::parse(pbp.part(Part::ParamSfo)).unwrap().str("TITLE"),
        Some("Test Title")
    );
    pbp.check_plain().unwrap();
    check_relocated(&Elf::parse(pbp.data_psp()).unwrap());
    assert_eq!(Part::DataPsar.name(), "DATA.PSAR");
    assert_eq!(
        Pbp::parse(&bytes[..30]).unwrap_err(),
        Error::TooShort("PBP header")
    );
    let mut bad = bytes.clone();
    bad[0] = 1;
    assert_eq!(Pbp::parse(&bad).unwrap_err(), Error::BadMagic("PBP"));
    let mut back = bytes;
    back[12..16].copy_from_slice(&0x10u32.to_le_bytes());
    assert!(matches!(Pbp::parse(&back), Err(Error::Invalid(_))));
}

fn dir_record(name: &[u8], lba: u32, size: u32, dir: bool) -> Vec<u8> {
    let len = (33 + name.len()).next_multiple_of(2);
    let mut r = vec![0u8; len];
    r[0] = len as u8;
    r[2..6].copy_from_slice(&lba.to_le_bytes());
    r[6..10].copy_from_slice(&lba.to_be_bytes());
    r[10..14].copy_from_slice(&size.to_le_bytes());
    r[14..18].copy_from_slice(&size.to_be_bytes());
    r[25] = if dir { 2 } else { 0 };
    r[28..30].copy_from_slice(&1u16.to_le_bytes());
    r[30..32].copy_from_slice(&1u16.to_be_bytes());
    r[32] = name.len() as u8;
    r[33..33 + name.len()].copy_from_slice(name);
    r
}

fn dir_sector(own: u32, parent: u32, kids: &[Vec<u8>]) -> Vec<u8> {
    let mut s = dir_record(&[0], own, 2048, true);
    s.extend(dir_record(&[1], parent, 2048, true));
    for k in kids {
        s.extend_from_slice(k);
    }
    s.resize(2048, 0);
    s
}

fn iso() -> (Vec<u8>, Vec<(&'static str, Vec<u8>)>) {
    let files: Vec<(&'static str, Vec<u8>)> = vec![
        ("PSP_GAME/PARAM.SFO", sfo()),
        (
            "PSP_GAME/SYSDIR/EBOOT.BIN",
            vec![0x7f, b'E', b'L', b'F', 1, 2, 3],
        ),
        ("PSP_GAME/SYSDIR/BOOT.BIN", vec![9; 3000]),
        ("PSP_GAME/USRDIR/DATA.BIN", vec![0xab; 10]),
    ];
    let mut img = vec![0u8; 16 * 2048];
    let mut pvd = vec![0u8; 2048];
    pvd[0] = 1;
    pvd[1..7].copy_from_slice(b"CD001\x01");
    pvd[128..130].copy_from_slice(&[0, 8]);
    pvd[156..190].copy_from_slice(&dir_record(&[0], 18, 2048, true)[..34]);
    img.extend_from_slice(&pvd);
    let mut term = vec![0u8; 2048];
    term[0] = 255;
    term[1..7].copy_from_slice(b"CD001\x01");
    img.extend_from_slice(&term);
    let sectors = |n: usize| n.div_ceil(2048) as u32;
    let l_param = 22;
    let l_eboot = l_param + sectors(files[0].1.len());
    let l_boot = l_eboot + sectors(files[1].1.len());
    let l_data = l_boot + sectors(files[2].1.len());
    img.extend(dir_sector(
        18,
        18,
        &[dir_record(b"PSP_GAME", 19, 2048, true)],
    ));
    img.extend(dir_sector(
        19,
        18,
        &[
            dir_record(b"PARAM.SFO;1", l_param, files[0].1.len() as u32, false),
            dir_record(b"SYSDIR", 20, 2048, true),
            dir_record(b"USRDIR", 21, 2048, true),
        ],
    ));
    img.extend(dir_sector(
        20,
        19,
        &[
            dir_record(b"EBOOT.BIN;1", l_eboot, files[1].1.len() as u32, false),
            dir_record(b"BOOT.BIN;1", l_boot, files[2].1.len() as u32, false),
        ],
    ));
    img.extend(dir_sector(
        21,
        19,
        &[dir_record(
            b"DATA.BIN;1",
            l_data,
            files[3].1.len() as u32,
            false,
        )],
    ));
    for (_, d) in &files {
        let mut padded = d.clone();
        padded.resize(d.len().next_multiple_of(2048), 0);
        img.extend(padded);
    }
    (img, files)
}

#[test]
fn iso_lists_and_reads_a_four_file_tree() {
    let (img, files) = iso();
    let mut iso = Iso::open(Cursor::new(img)).unwrap();
    assert_eq!(iso.files().unwrap().len(), 4);
    for (path, data) in &files {
        assert_eq!(&iso.read_file(path).unwrap(), data);
    }
    assert_eq!(
        iso.read_file("psp_game/sysdir/eboot.bin;1").unwrap(),
        files[1].1
    );
    let names: Vec<_> = iso
        .list_dir("PSP_GAME")
        .unwrap()
        .into_iter()
        .map(|e| (e.name, e.dir))
        .collect();
    assert_eq!(
        names,
        [
            ("PARAM.SFO".to_string(), false),
            ("SYSDIR".to_string(), true),
            ("USRDIR".to_string(), true)
        ]
    );
    assert_eq!(iso.param_sfo().unwrap().str("DISC_ID"), Some("ULUS00000"));
    assert_eq!(iso.boot_executable().unwrap(), files[1].1);
    assert_eq!(
        iso.read_file("PSP_GAME/NOPE").unwrap_err(),
        Error::NotFound("PSP_GAME/NOPE".into())
    );
    assert!(iso.read_file("PSP_GAME").is_err());
    assert!(Iso::open(Cursor::new(vec![0u8; 40_000])).is_err());
}

#[test]
fn iso_without_eboot_falls_back_to_boot_bin() {
    let (mut img, files) = iso();
    let at = 20 * 2048;
    let name = img[at..at + 2048]
        .windows(11)
        .position(|w| w == b"EBOOT.BIN;1")
        .unwrap()
        + at;
    img[name..name + 5].copy_from_slice(b"ZBOOT");
    let mut iso = Iso::open(Cursor::new(img)).unwrap();
    assert_eq!(iso.boot_executable().unwrap(), files[2].1);
}

#[test]
fn extracted_directory_tree_reads_like_an_iso() {
    let root = std::path::Path::new(env!("CARGO_TARGET_TMPDIR"))
        .join(format!("relift-psp-tree-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&root);
    let (_, files) = iso();
    for (path, data) in &files {
        let lower = path.to_ascii_lowercase();
        let p = root.join(lower);
        std::fs::create_dir_all(p.parent().unwrap()).unwrap();
        relift_cache::write_if_changed(&p, data).unwrap();
    }
    let mut tree = DirTree::new(&root);
    assert_eq!(tree.files().unwrap().len(), 4);
    assert_eq!(tree.read("PSP_GAME/SYSDIR/BOOT.BIN").unwrap(), files[2].1);
    assert_eq!(tree.param_sfo().unwrap().str("TITLE"), Some("Test Title"));
    assert_eq!(tree.boot_executable().unwrap(), files[1].1);
    assert!(matches!(
        tree.read("PSP_GAME/missing"),
        Err(Error::NotFound(_))
    ));
    assert!(matches!(tree.read("../x"), Err(Error::Invalid(_))));
    std::fs::remove_dir_all(&root).unwrap();
}
