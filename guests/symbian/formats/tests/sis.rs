//! SIS installers: synthetic round trips through [`SisBuilder`] and every
//! malformed case the reader names.

use relift_symbian_formats::sis::{
    BuildFile, BuildLine, Certificates, CompareOp, Expr, FileType, Line, Release, Requisite, Sis,
    SisBuilder, SisError, SisType, UID_SIS, UID1_SISX, UID2_EPOC5, UID2_EPOC6, file_checksum,
};
use relift_symbian_formats::uid_checksum;

const APP_UID: u32 = 0x1000_0F00;

fn payload(n: usize) -> Vec<u8> {
    (0..n).map(|i| (i * 7 % 251) as u8).collect()
}

fn demo() -> SisBuilder {
    let mut b = SisBuilder::new(APP_UID);
    b.languages = vec![1, 2];
    b.options = 0x0001 | 0x0010;
    b.version = (1, 5);
    b.component_names = vec!["Demo".to_string(), "Démo".to_string()];
    b.lines = vec![
        BuildLine::File(BuildFile::standard(
            "!:\\system\\apps\\demo\\demo.app",
            &payload(3000),
        )),
        BuildLine::File(BuildFile {
            file_type: FileType::Standard,
            details: 0,
            source: "demo.r01".to_string(),
            target: "!:\\system\\apps\\demo\\demo.rsc".to_string(),
            mime: String::new(),
            data: vec![b"english".to_vec(), b"french!".to_vec()],
            multi: true,
        }),
        BuildLine::If(Expr::Compare(
            CompareOp::Eq,
            Box::new(Expr::Attribute(0x2001)),
            Box::new(Expr::Number(1)),
        )),
        BuildLine::File(BuildFile {
            file_type: FileType::Text,
            details: 1,
            source: String::new(),
            target: String::new(),
            mime: String::new(),
            data: vec![b"read me".to_vec()],
            multi: false,
        }),
        BuildLine::ElseIf(Expr::Not(Box::new(Expr::Exists(Box::new(Expr::Str(
            "c:\\system\\data\\x.dat".to_string(),
        )))))),
        BuildLine::File(BuildFile {
            file_type: FileType::Null,
            details: 0,
            source: String::new(),
            target: "c:\\system\\apps\\demo\\save.dat".to_string(),
            mime: String::new(),
            data: vec![Vec::new()],
            multi: false,
        }),
        BuildLine::Else,
        BuildLine::File(BuildFile {
            file_type: FileType::Mime,
            details: 0x100,
            source: String::new(),
            target: "!:\\system\\apps\\demo\\x.txt".to_string(),
            mime: "text/plain".to_string(),
            data: vec![b"mime".to_vec()],
            multi: false,
        }),
        BuildLine::EndIf,
        BuildLine::Options(vec![
            vec!["Sound".to_string(), "Son".to_string()],
            vec!["Music".to_string(), "Musique".to_string()],
        ]),
        BuildLine::File(BuildFile {
            file_type: FileType::Run,
            details: 0x202,
            source: String::new(),
            target: "!:\\system\\apps\\demo\\setup.exe".to_string(),
            mime: String::new(),
            data: vec![b"run".to_vec()],
            multi: false,
        }),
    ];
    b.requisites = vec![Requisite {
        uid: 0x1000_1234,
        major: 2,
        minor: 3,
        variant: 0,
        names: vec!["Runtime".to_string(), "Moteur".to_string()],
    }];
    b.capabilities = vec![(1, 2)];
    b.certificates = Some(Certificates {
        time: [2004, 1, 2, 3, 4, 5],
        count: 2,
    });
    b
}

#[test]
fn a_built_installer_reads_back() {
    let bytes = demo().build();
    let sis = Sis::parse(&bytes).expect("parses");
    let h = &sis.header;
    assert_eq!(h.uids[0], APP_UID);
    assert_eq!(h.uids[1], UID2_EPOC6);
    assert_eq!(h.uids[2], UID_SIS);
    assert_eq!(h.uids[3], uid_checksum(APP_UID, UID2_EPOC6, UID_SIS));
    assert_eq!(h.release, Release::Epoc6);
    assert_eq!(h.kind, SisType::App);
    assert_eq!((h.major, h.minor), (1, 5));
    assert_eq!(h.install_drive, 0x21);
    assert_eq!(h.installer_version, 200);
    assert!(h.options.unicode());
    assert!(h.options.shutdown_apps());
    assert!(!h.options.no_compress());
    assert!(!h.options.distributable());
    assert!(h.compressed());
    assert_eq!(sis.languages, vec![1, 2]);
    assert_eq!(sis.component_names, vec!["Demo", "Démo"]);
    assert_eq!(sis.requisites.len(), 1);
    assert_eq!(sis.requisites[0].uid, 0x1000_1234);
    assert_eq!((sis.requisites[0].major, sis.requisites[0].minor), (2, 3));
    assert_eq!(sis.requisites[0].names, vec!["Runtime", "Moteur"]);
    assert_eq!(sis.capabilities, vec![(1, 2)]);
    assert_eq!(
        sis.certificates,
        Some(Certificates {
            time: [2004, 1, 2, 3, 4, 5],
            count: 2
        })
    );
    assert_eq!(sis.lines.len(), 11);
    assert!(matches!(
        &sis.lines[2],
        Line::If(Expr::Compare(CompareOp::Eq, l, r))
            if **l == Expr::Attribute(0x2001) && **r == Expr::Number(1)
    ));
    assert!(matches!(&sis.lines[4], Line::ElseIf(Expr::Not(_))));
    assert_eq!(sis.lines[6], Line::Else);
    assert_eq!(sis.lines[8], Line::EndIf);
    match &sis.lines[9] {
        Line::Options { options, selected } => {
            assert_eq!(options[1], vec!["Music", "Musique"]);
            assert_eq!(*selected, [0xFF; 16]);
        }
        other => panic!("{other:?}"),
    }
    let files: Vec<_> = sis.files().collect();
    assert_eq!(files.len(), 6);
    assert_eq!(files[0].target, "!:\\system\\apps\\demo\\demo.app");
    assert_eq!(
        files[0].target_path(),
        (
            Some('!'),
            vec![
                "system".to_string(),
                "apps".to_string(),
                "demo".to_string(),
                "demo.app".to_string()
            ]
        )
    );
    assert_eq!(sis.file_data(files[0], 0).expect("data"), payload(3000));
    assert!(files[0].parts[0].length < 3000);
    assert_eq!(files[0].parts[0].original_length, 3000);
    assert!(files[1].multi);
    assert_eq!(files[1].source, "demo.r01");
    assert_eq!(sis.file_data(files[1], 0).expect("en"), b"english");
    assert_eq!(sis.file_data(files[1], 1).expect("fr"), b"french!");
    assert!(matches!(
        sis.file_data(files[1], 2),
        Err(SisError::NoLanguage { index: 2, parts: 2 })
    ));
    assert_eq!(files[2].file_type, FileType::Text);
    assert_eq!(files[2].details, 1);
    assert_eq!(files[3].file_type, FileType::Null);
    assert_eq!(files[4].file_type, FileType::Mime);
    assert_eq!(files[4].mime, "text/plain");
    assert_eq!(files[5].file_type, FileType::Run);
    assert_eq!(files[5].details, 0x202);
    assert_eq!(sis.file_data(files[5], 0).expect("run"), b"run");
    let order: Vec<_> = sis.install_order().collect();
    assert!(matches!(order[0], Line::File(f) if f.file_type == FileType::Run));
}

#[test]
fn uncompressed_and_narrow_installers_read_back() {
    let mut b = demo();
    b.options = 0x0008 | 0x0002;
    let sis = Sis::parse(&b.build()).expect("parses");
    assert!(!sis.header.compressed());
    assert!(sis.header.options.distributable());
    let f = sis.files().next().expect("file");
    assert_eq!(f.parts[0].length, 3000);
    assert_eq!(sis.file_data(f, 0).expect("data"), payload(3000));
    assert_eq!(sis.component_names[0], "Demo");
}

#[test]
fn an_epoc5_installer_reads_back() {
    let mut b = demo();
    b.release = Release::Epoc5;
    b.capabilities.clear();
    b.options = 0x0001;
    let bytes = b.build();
    let sis = Sis::parse(&bytes).expect("parses");
    assert_eq!(sis.header.uids[1], UID2_EPOC5);
    assert_eq!(sis.header.release, Release::Epoc5);
    assert!(!sis.header.compressed());
    let f = sis.files().next().expect("file");
    assert_eq!(sis.file_data(f, 0).expect("data"), payload(3000));
    assert_eq!(f.mime, "");
}

#[test]
fn every_installer_type_is_named() {
    for (raw, kind) in [
        (0, SisType::App),
        (1, SisType::System),
        (2, SisType::Option),
        (3, SisType::Config),
        (4, SisType::Patch),
        (5, SisType::Upgrade),
        (9, SisType::Other(9)),
    ] {
        let mut b = demo();
        b.kind = raw;
        assert_eq!(Sis::parse(&b.build()).expect("parses").header.kind, kind);
    }
}

#[test]
fn every_condition_round_trips() {
    let n = |v| Box::new(Expr::Number(v));
    let a = |v| Box::new(Expr::Attribute(v));
    let conds = vec![
        Expr::Compare(CompareOp::Ne, a(0), n(2)),
        Expr::Compare(CompareOp::Gt, a(1), n(2)),
        Expr::Compare(CompareOp::Lt, a(2), n(2)),
        Expr::Compare(CompareOp::Ge, a(3), n(2)),
        Expr::Compare(CompareOp::Le, a(4), n(2)),
        Expr::And(
            Box::new(Expr::Compare(CompareOp::Eq, a(8), n(0))),
            Box::new(Expr::Or(
                Box::new(Expr::DevCap(n(3))),
                Box::new(Expr::AppCap(n(0x1000_0001), n(4))),
            )),
        ),
    ];
    let mut b = SisBuilder::new(APP_UID);
    for c in &conds {
        b.lines.push(BuildLine::If(c.clone()));
        b.lines.push(BuildLine::EndIf);
    }
    let sis = Sis::parse(&b.build()).expect("parses");
    let got: Vec<_> = sis
        .lines
        .iter()
        .filter_map(|l| match l {
            Line::If(e) => Some(e.clone()),
            _ => None,
        })
        .collect();
    assert_eq!(got, conds);
}

#[test]
fn a_component_installer_is_read_from_its_parent() {
    let mut inner = SisBuilder::new(0x1000_5555);
    inner.component_names = vec!["Inner".to_string()];
    inner.lines = vec![BuildLine::File(BuildFile::standard(
        "!:\\system\\libs\\inner.dll",
        b"dll",
    ))];
    let inner = inner.build();
    let mut outer = SisBuilder::new(APP_UID);
    outer.lines = vec![
        BuildLine::File(BuildFile {
            file_type: FileType::Component,
            details: 0x1000_5555,
            source: "inner.sis".to_string(),
            target: String::new(),
            mime: String::new(),
            data: vec![inner],
            multi: false,
        }),
        BuildLine::File(BuildFile::standard("!:\\x", b"x")),
    ];
    let sis = Sis::parse(&outer.build()).expect("parses");
    let files: Vec<_> = sis.files().collect();
    let comp = sis.component(files[0], 0).expect("component");
    assert_eq!(comp.header.uids[0], 0x1000_5555);
    assert_eq!(comp.component_names, vec!["Inner"]);
    assert!(matches!(
        sis.component(files[1], 0),
        Err(SisError::NotComponent { .. })
    ));
}

fn put32(b: &mut [u8], at: usize, v: u32) {
    b[at..at + 4].copy_from_slice(&v.to_le_bytes());
}

fn get32(b: &[u8], at: usize) -> u32 {
    u32::from_le_bytes(b[at..at + 4].try_into().expect("4 bytes"))
}

fn reseal(mut b: Vec<u8>) -> Vec<u8> {
    let crc = file_checksum(&b, get32(&b, 0x44));
    b[0x10..0x12].copy_from_slice(&crc.to_le_bytes());
    b
}

fn err(b: &[u8]) -> SisError {
    Sis::parse(b).expect_err("must be rejected")
}

#[test]
fn short_files_and_foreign_uids_are_named() {
    let bytes = demo().build();
    assert!(matches!(err(&bytes[..0x40]), SisError::TooShort { .. }));
    assert!(matches!(err(&bytes[..0x50]), SisError::TooShort { .. }));
    let mut b = bytes.clone();
    put32(&mut b, 8, 0x1020_1A7A);
    assert!(matches!(err(&b), SisError::NotSis { uid3: 0x1020_1A7A }));
    let mut b = bytes.clone();
    put32(&mut b, 4, 0x1000_0419);
    assert!(matches!(
        err(&b),
        SisError::UnknownRelease { uid2: 0x1000_0419 }
    ));
    let mut b = bytes;
    put32(&mut b, 12, 7);
    assert!(matches!(err(&b), SisError::UidChecksum { stored: 7, .. }));
}

#[test]
fn a_bad_checksum_is_named() {
    let mut b = demo().build();
    let last = b.len() - 1;
    b[last] ^= 1;
    assert!(matches!(err(&b), SisError::Checksum { .. }));
}

#[test]
fn the_signature_block_is_outside_the_checksum() {
    let mut b = demo().build();
    let sig = b.len() as u32;
    b.extend_from_slice(b"signature");
    put32(&mut b, 0x44, sig);
    let b = reseal(b);
    Sis::parse(&b).expect("parses");
    let mut c = b.clone();
    let last = c.len() - 1;
    c[last] ^= 1;
    Sis::parse(&c).expect("the signature is not summed");
}

#[test]
fn records_outside_the_file_are_named() {
    for field in [0x30, 0x34, 0x38, 0x3C, 0x40, 0x48] {
        let mut b = demo().build();
        put32(&mut b, field, 0x00FF_FFF0);
        assert!(
            matches!(err(&reseal(b)), SisError::OutOfBounds { .. }),
            "field {field:#x}"
        );
    }
}

fn first_line(b: &[u8]) -> usize {
    get32(b, 0x34) as usize
}

#[test]
fn an_unknown_line_or_file_type_is_named() {
    let mut b = demo().build();
    let p = first_line(&b);
    put32(&mut b, p, 9);
    assert!(matches!(
        err(&reseal(b)),
        SisError::UnknownLine { kind: 9, .. }
    ));
    let mut b = demo().build();
    let p = first_line(&b);
    put32(&mut b, p + 4, 6);
    assert!(matches!(
        err(&reseal(b)),
        SisError::UnknownFileType { kind: 6, .. }
    ));
}

#[test]
fn a_target_name_outside_the_file_or_odd_is_named() {
    let mut b = demo().build();
    let p = first_line(&b);
    put32(&mut b, p + 24, 0x7FFF_FFFF);
    assert!(matches!(err(&reseal(b)), SisError::OutOfBounds { .. }));
    let mut b = demo().build();
    let p = first_line(&b);
    let len = get32(&b, p + 20);
    put32(&mut b, p + 20, len - 1);
    assert!(matches!(err(&reseal(b)), SisError::BadString { .. }));
}

#[test]
fn malformed_conditions_are_named() {
    let mut s = SisBuilder::new(APP_UID);
    s.lines = vec![
        BuildLine::If(Expr::Not(Box::new(Expr::Number(1)))),
        BuildLine::EndIf,
    ];
    let good = s.build();
    let p = first_line(&good);
    let mut b = good.clone();
    put32(&mut b, p + 12, 15);
    assert!(matches!(err(&reseal(b)), SisError::Expression { .. }));
    let mut b = good.clone();
    put32(&mut b, p + 4, 8);
    assert!(matches!(err(&reseal(b)), SisError::Expression { .. }));
    let mut b = good.clone();
    let size = get32(&b, p + 4);
    put32(&mut b, p + 4, size + 4);
    assert!(Sis::parse(&reseal(b)).is_err());

    let mut deep = Expr::Number(0);
    for _ in 0..100 {
        deep = Expr::Not(Box::new(deep));
    }
    let mut s = SisBuilder::new(APP_UID);
    s.lines = vec![BuildLine::If(deep), BuildLine::EndIf];
    assert!(matches!(err(&s.build()), SisError::Expression { .. }));
}

#[test]
fn data_that_does_not_inflate_or_has_the_wrong_length_is_named() {
    let bytes = demo().build();
    let sis = Sis::parse(&bytes).expect("parses");
    let f = sis.files().next().expect("file").clone();
    let mut b = bytes.clone();
    let at = f.parts[0].offset as usize;
    for byte in &mut b[at..at + 8] {
        *byte = 0xFF;
    }
    let s = Sis::parse(&reseal(b)).expect("parses");
    assert!(matches!(s.file_data(&f, 0), Err(SisError::Inflate { .. })));

    let mut wrong = f.clone();
    wrong.parts[0].original_length = 10;
    assert!(matches!(
        sis.file_data(&wrong, 0),
        Err(SisError::Length { expected: 10, .. })
    ));
    wrong.parts[0].original_length = 5000;
    assert!(matches!(
        sis.file_data(&wrong, 0),
        Err(SisError::Length { found: 3000, .. })
    ));
    wrong.parts[0].offset = 0x7FFF_FFF0;
    assert!(matches!(
        sis.file_data(&wrong, 0),
        Err(SisError::OutOfBounds { .. })
    ));
}

#[test]
fn every_truncation_or_flip_is_an_error_never_a_panic() {
    let bytes = demo().build();
    for n in 0..bytes.len() {
        let _ = Sis::parse(&bytes[..n]);
    }
    for i in 0..bytes.len() {
        let mut b = bytes.clone();
        b[i] ^= 0xFF;
        if let Ok(s) = Sis::parse(&reseal(b)) {
            for f in s.files() {
                for l in 0..f.parts.len() {
                    let _ = s.file_data(f, l);
                }
            }
        }
    }
}

#[test]
fn a_sisx_installer_is_recognised_and_refused_by_name() {
    let mut b = UID1_SISX.to_le_bytes().to_vec();
    b.extend_from_slice(&[0; 8]);
    assert_eq!(
        Sis::parse(&b).expect_err("refused"),
        SisError::UnsupportedSisx
    );
    let mut b = demo().build();
    b[0..4].copy_from_slice(&UID1_SISX.to_le_bytes());
    assert_eq!(
        Sis::parse(&b).expect_err("refused"),
        SisError::UnsupportedSisx
    );
}
