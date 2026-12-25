//! The TI readers against synthetic files.

use relift_ticalc_formats::flash::{self, DataType, Device, Payload};
use relift_ticalc_formats::mfile::{self, MFile};
use relift_ticalc_formats::rom::Source;
use relift_ticalc_formats::synth::{
    MItem, ZVar, ce_asm_body, hex_record, hex_text, m_file, m68k_asm_data, program_data, rom, tifl,
    z_backup, z_file, z80_asm_body, z80_hex_body,
};
use relift_ticalc_formats::zfile::{self, Body};
use relift_ticalc_formats::{Error, File, Model, ProgramKind, Rom, parse_file};

fn var<'a>(type_id: u8, name: &'a str, data: &'a [u8]) -> ZVar<'a> {
    ZVar {
        type_id,
        name,
        archived: false,
        data,
    }
}

fn vars(f: &zfile::ZFile) -> &[zfile::Entry] {
    match &f.body {
        Body::Vars(v) => v,
        Body::Backup(_) => panic!("expected variables"),
    }
}

#[test]
fn z83f_group_with_archived_flag_and_checksum() {
    let a = [1, 2, 3];
    let mut b = var(0x15, "DATA", &[9; 5]);
    b.archived = true;
    let f = z_file(true, "group", &[var(0x00, "A", &a), b]);
    let p = zfile::parse(&f).expect("a valid file");
    assert_eq!(p.sig, zfile::Sig::Ti83f);
    assert_eq!(p.comment, "group");
    assert!(p.checksum_ok());
    let v = vars(&p);
    assert_eq!(v.len(), 2);
    assert_eq!(
        (v[0].type_id, v[0].name.as_str(), v[0].archived),
        (0, "A", false)
    );
    assert_eq!(
        (v[1].type_id, v[1].archived, v[1].version),
        (0x15, true, Some(0))
    );
    assert_eq!(v[1].data, vec![9; 5]);
    assert_eq!(zfile::type_name(0x15), "appvar");
    assert_eq!(zfile::type_name(0x17), "group");
}

#[test]
fn z83_short_headers() {
    let f = z_file(false, "", &[var(0x05, "PRG", &program_data(&[0x3F]))]);
    let p = zfile::parse(&f).expect("a valid file");
    assert_eq!(p.sig, zfile::Sig::Ti83);
    assert_eq!(vars(&p)[0].version, None);
    assert_eq!(
        vars(&p)[0].program.as_ref().map(|x| x.kind),
        Some(ProgramKind::Basic)
    );
}

#[test]
fn checksum_mismatch_is_a_flag_and_a_strict_error() {
    let mut f = z_file(true, "x", &[var(0x00, "A", &[1])]);
    let n = f.len();
    f[n - 1] ^= 0xFF;
    let p = zfile::parse(&f).expect("still parses");
    assert!(!p.checksum_ok());
    assert!(matches!(
        zfile::parse_strict(&f),
        Err(Error::Checksum { .. })
    ));
    assert!(zfile::parse_strict(&z_file(true, "x", &[])).is_ok());
}

#[test]
fn z80_asm_programs_are_classified() {
    let code = [0xC9, 0x00, 0x3E, 0x01];
    let hex = z80_hex_body(&code);
    let f = z_file(
        true,
        "",
        &[
            var(0x05, "ASM", &program_data(&z80_asm_body(&code))),
            var(0x06, "HEX", &program_data(&hex)),
            var(0x05, "BAS", &program_data(&[0xDE, 0x2A, 0x3F])),
        ],
    );
    let p = zfile::parse(&f).expect("valid");
    let v = vars(&p);
    let a = v[0].program.as_ref().expect("classified");
    assert_eq!(
        (a.kind, a.load_addr, a.code.clone()),
        (ProgramKind::Z80Asm, Some(0x9D95), code.to_vec())
    );
    assert!(a.len_ok);
    let h = v[1].program.as_ref().expect("classified");
    assert_eq!(
        (h.kind, h.load_addr, h.code.clone()),
        (ProgramKind::Z80AsmHex, Some(0x9D95), code.to_vec())
    );
    assert_eq!(
        v[2].program.as_ref().map(|x| x.kind),
        Some(ProgramKind::Basic)
    );
    assert_eq!(ProgramKind::Z80AsmHex.name(), "z80-asm-hex");
}

#[test]
fn ce_programs_are_classified_on_the_ez80_family() {
    let d = program_data(&ce_asm_body(&[0xC9]));
    let p = relift_ticalc_formats::program::classify(relift_ticalc_formats::Family::Ez80, &d)
        .expect("classified");
    assert_eq!((p.kind, p.load_addr), (ProgramKind::CeAsm, Some(0xD1A881)));
    let z = relift_ticalc_formats::program::classify(relift_ticalc_formats::Family::Z80, &d)
        .expect("classified");
    assert_eq!(z.kind, ProgramKind::Basic);
    assert!(
        relift_ticalc_formats::program::classify(relift_ticalc_formats::Family::Z80, &[1])
            .is_none()
    );
}

#[test]
fn backups_have_three_sections() {
    let f = z_backup(true, [&[1, 2], &[3], &[4, 5, 6]], 0x9D95);
    let p = zfile::parse(&f).expect("valid");
    match p.body {
        Body::Backup(b) => {
            assert_eq!(
                (b.first, b.second, b.third),
                (vec![1, 2], vec![3], vec![4, 5, 6])
            );
            assert_eq!((b.type_id, b.address), (0x13, 0x9D95));
        }
        Body::Vars(_) => panic!("expected a backup"),
    }
    assert!(zfile::parse(&z_backup(false, [&[], &[], &[]], 0)).is_ok());
}

#[test]
fn unsupported_models_and_truncation() {
    for (sig, m) in [
        (b"**TI82**", "TI-82"),
        (b"**TI85**", "TI-85"),
        (b"**TI86**", "TI-86"),
    ] {
        let mut f = sig.to_vec();
        f.extend([0x1A, 0x0A, 0]);
        assert_eq!(parse_file(&f), Err(Error::UnsupportedModel(m)));
    }
    assert_eq!(parse_file(&[]), Err(Error::Empty));
    assert_eq!(parse_file(b"hello world"), Err(Error::UnknownSignature));
    let f = z_file(true, "", &[var(0, "A", &[1, 2, 3])]);
    assert!(matches!(
        zfile::parse(&f[..f.len() - 5]),
        Err(Error::Truncated(_))
    ));
}

fn mfile_of(f: &[u8]) -> MFile {
    mfile::parse(f).expect("a valid file")
}

#[test]
fn m68k_folders_variables_and_attributes() {
    let items = [
        MItem::Var("main1", 0x0B, 0, b"\0\0\0\0hello"),
        MItem::Folder("games", 2),
        MItem::Var("a", 0x12, 1, b"\0\0\0\0x"),
        MItem::Var("b", 0x0C, 2, b"\0\0\0\0y"),
    ];
    let f = m_file(b"**TI92P*", "main", "c", &items);
    let p = mfile_of(&f);
    assert_eq!(p.sig, mfile::Sig::Ti92p);
    assert_eq!(
        (p.default_folder.as_str(), p.comment.as_str()),
        ("main", "c")
    );
    assert_eq!(p.folders.len(), 1);
    assert_eq!(p.folders[0].vars, 2);
    assert_eq!(p.vars.len(), 3);
    assert_eq!(
        (p.vars[0].folder.as_str(), p.vars[0].name.as_str()),
        ("main", "main1")
    );
    assert_eq!(
        (p.vars[1].folder.as_str(), p.vars[1].attribute),
        ("games", 1)
    );
    assert_eq!(p.vars[2].attribute, 2);
    assert!(p.checksums_ok());
    assert_eq!(p.declared_size as usize, f.len());
    assert_eq!(mfile::type_name(0x12), "program");
}

#[test]
fn m68k_signatures() {
    for (sig, s) in [
        (b"**TI89**", mfile::Sig::Ti89),
        (b"**TI92**", mfile::Sig::Ti92),
        (b"**TI92P*", mfile::Sig::Ti92p),
        (b"**V200**", mfile::Sig::V200),
    ] {
        let f = m_file(sig, "", "", &[MItem::Var("v", 0x0B, 0, b"\0\0\0\0t")]);
        assert_eq!(mfile_of(&f).sig, s);
        assert!(matches!(parse_file(&f), Ok(File::M68k(_))));
    }
}

#[test]
fn m68k_checksum_flag_and_strict_error() {
    let mut f = m_file(
        b"**TI89**",
        "",
        "",
        &[MItem::Var("v", 0x0B, 0, b"\0\0\0\0t")],
    );
    let n = f.len();
    f[n - 2] ^= 1;
    let p = mfile_of(&f);
    assert!(!p.vars[0].checksum_ok());
    assert!(matches!(
        mfile::parse_strict(&f),
        Err(Error::Checksum { .. })
    ));
}

#[test]
fn m68k_assembly_size_and_tag() {
    let good = m68k_asm_data(&[0x4E, 0x75]);
    let mut bad = good.clone();
    let n = bad.len();
    bad[n - 1] = 0;
    let f = m_file(
        b"**TI89**",
        "main",
        "",
        &[
            MItem::Var("g", 0x21, 0, &good),
            MItem::Var("b", 0x21, 0, &bad),
        ],
    );
    let p = mfile_of(&f);
    let a = p.vars[0].asm.as_ref().expect("summarised");
    assert!(a.size_ok && a.tag_ok);
    assert_eq!((a.tag, a.code_len), (0xF3, 2));
    let b = p.vars[1].asm.as_ref().expect("summarised");
    assert!(b.size_ok && !b.tag_ok);
}

#[test]
fn m68k_bad_data_signature() {
    let mut f = m_file(
        b"**TI89**",
        "",
        "",
        &[MItem::Var("v", 0x0B, 0, b"\0\0\0\0t")],
    );
    f[60 + 16 + 4] = 0;
    assert!(matches!(mfile::parse(&f), Err(Error::Malformed(_))));
}

#[test]
fn flash_z80_app_decodes_pages() {
    let code: Vec<u8> = (0..40).collect();
    let data = hex_text(&[(0x1D, 0x4000, &code), (0x1E, 0x4000, &[1, 2, 3])]);
    let f = tifl("MyApp", 0x73, 0x24, 0, &data);
    let File::Flash(p) = parse_file(&f).expect("valid") else {
        panic!("expected flash");
    };
    assert_eq!(p.headers.len(), 1);
    let h = &p.headers[0];
    assert_eq!(h.name, "MyApp");
    assert_eq!((h.device, h.data_type), (Device::Ti83p, DataType::App));
    assert_eq!(h.date.as_deref(), Some("24/12/2026"));
    assert_eq!(h.revision, [2, 1]);
    assert_eq!(h.hardware_id, None);
    let Payload::Pages(pages) = &h.payload else {
        panic!("expected pages");
    };
    assert_eq!(pages.len(), 2);
    assert_eq!(
        (pages[0].page, pages[0].offset, pages[0].bytes.clone()),
        (0x1D, 0x4000, code)
    );
    assert_eq!(
        (pages[1].page, pages[1].bytes.clone()),
        (0x1E, vec![1, 2, 3])
    );
    assert_eq!(h.data_len(), 43);
    assert_eq!(h.size as usize, data.len());
}

#[test]
fn flash_hex_record_checksum_is_checked() {
    let mut data = hex_text(&[(1, 0x4000, &[1, 2, 3, 4])]);
    let at = data.iter().position(|c| *c == b'\n').expect("a line") + 12;
    data[at] = if data[at] == b'0' { b'1' } else { b'0' };
    let f = tifl("A", 0x73, 0x24, 0, &data);
    assert!(matches!(parse_file(&f), Err(Error::BadRecord { .. })));
    let f = tifl("A", 0x73, 0x24, 0, b"not hex\r\n");
    assert!(matches!(parse_file(&f), Err(Error::BadHex { line: 1 })));
    assert_eq!(hex_record(0, 1, &[]), ":00000001FF");
}

#[test]
fn flash_multiple_headers_and_68k_raw() {
    let lic = tifl("", 0x73, 0x3E, 0, b"license text");
    let app = tifl("APP", 0x98, 0x24, 3, &[1, 2, 3, 4]);
    let os = tifl("basecode", 0x88, 0x23, 1, &[9; 10]);
    let mut f = lic;
    f.extend(&app);
    f.extend(&os);
    let p = flash::parse(&f).expect("valid");
    assert_eq!(p.headers.len(), 3);
    assert_eq!(p.headers[0].data_type, DataType::License);
    assert!(matches!(p.headers[0].payload, Payload::Raw(_)));
    assert_eq!(
        (p.headers[1].device, p.headers[1].hardware_id),
        (Device::Ti89, Some(3))
    );
    assert_eq!(p.headers[1].payload, Payload::Raw(vec![1, 2, 3, 4]));
    assert_eq!(
        (p.headers[2].device, p.headers[2].data_type),
        (Device::Ti92p, DataType::Os)
    );
    assert_eq!(p.headers[2].name, "basecode");
}

#[test]
fn flash_trailing_checksum_is_reported() {
    let mut f = tifl("APP", 0x98, 0x24, 3, &[1, 2, 3, 4]);
    f.extend(10u16.to_le_bytes());
    let p = flash::parse(&f).expect("valid");
    assert_eq!(p.headers[0].checksum, Some((10, true)));
    let n = f.len();
    f[n - 2] = 0;
    assert_eq!(
        flash::parse(&f).expect("valid").headers[0].checksum,
        Some((0, false))
    );
    assert!(flash::parse(&f[..40]).is_err());
}

#[test]
fn rom_sizes_name_models() {
    for (len, m) in [
        (256 * 1024, Model::Ti83),
        (512 * 1024, Model::Ti83p),
        (1024 * 1024, Model::Ti84p),
    ] {
        let r = Rom::parse(&rom(len, &[]), None).expect("a known size");
        assert_eq!((r.model, r.source, r.ambiguous), (m, Source::Size, false));
    }
}

#[test]
fn rom_two_mib_evidence_and_ambiguity() {
    let len = 2048 * 1024;
    let z = Rom::parse(&rom(len, &[0xF3, 0x18, 0x10]), None).expect("valid");
    assert_eq!(
        (z.model, z.source, z.ambiguous),
        (Model::Ti84pse, Source::Evidence, true)
    );
    assert_eq!(z.alternatives, vec![Model::Ti83pse]);
    let head = [0, 0x04, 0, 0, 0, 0x20, 0x01, 0x00];
    let m = Rom::parse(&rom(len, &head), None).expect("valid");
    assert_eq!(
        (m.model, m.source, m.ambiguous),
        (Model::Ti89, Source::Evidence, true)
    );
    assert_eq!(m.alternatives, vec![Model::Ti92p]);
    let n = Rom::parse(&rom(len, &[0x55]), None).expect("valid");
    assert_eq!(
        (n.source, n.ambiguous, n.alternatives.len()),
        (Source::Size, true, 3)
    );
    let ce = Rom::parse(&rom(4096 * 1024, &[]), None).expect("valid");
    assert_eq!(ce.model, Model::Ti84pce);
    assert_eq!(ce.alternatives, vec![Model::Ti89t, Model::V200]);
}

#[test]
fn rom_override_and_errors() {
    let img = rom(4096 * 1024, &[]);
    let r = Rom::parse(&img, Some("v200")).expect("fits");
    assert_eq!(
        (r.model, r.source, r.ambiguous),
        (Model::V200, Source::Override, false)
    );
    assert_eq!(
        Rom::parse(&img, Some("ti83")),
        Err(Error::SizeMismatch {
            model: "ti83".into(),
            len: 4096 * 1024
        })
    );
    assert_eq!(
        Rom::parse(&img, Some("zz")),
        Err(Error::UnknownModel("zz".into()))
    );
    assert_eq!(Rom::parse(&[], None), Err(Error::Empty));
    assert_eq!(
        Rom::parse(&rom(5000, &[]), None),
        Err(Error::UnknownSize(5000))
    );
    for m in Model::ALL {
        assert_eq!(Model::from_name(m.name()), Some(m));
    }
}
