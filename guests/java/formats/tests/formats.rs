use std::io::Write;
use std::path::{Path, PathBuf};

use relift_java_formats::class::{ClassError, ClassFile, Constant, VType, decode_modified_utf8};
use relift_java_formats::jar::{Jar, JarError};
use relift_java_formats::manifest::{AttrError, Manifest, parse_jad};
use relift_java_formats::midlet::{Cldc, Midp, Suite, SuiteError};
use relift_java_formats::suite::{App, AppError, Screen};

fn fixture(name: &str) -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR"))
        .join("tests/fixtures")
        .join(name)
}

fn read(name: &str) -> Vec<u8> {
    std::fs::read(fixture(name)).unwrap()
}

fn midlet_app(jad: Option<&[u8]>) -> Result<App, AppError> {
    App::read(Jar::open(fixture("midlet.jar")).unwrap(), jad)
}

#[test]
fn the_midlet_suite_merges_its_jad_over_the_manifest() {
    let jad = read("midlet.jad");
    let app = midlet_app(Some(&jad)).unwrap();
    let suite = &app.suite;
    assert_eq!(suite.profile, Midp::V2_0);
    assert_eq!(suite.configuration, Cldc::V1_1);
    assert_eq!(suite.midlets.len(), 1);
    let m = &suite.midlets[0];
    assert_eq!(m.number, 1);
    assert_eq!(m.name, "Fixture Game");
    assert_eq!(m.icon.as_deref(), Some("/icon.png"));
    assert_eq!(m.class, "fx.midlet.Game");
    assert_eq!(suite.attrs.get("MIDlet-Description"), Some("From the JAD"));
    assert_eq!(suite.attrs.get("midlet-jar-url"), Some("midlet.jar"));
    assert_eq!(
        app.screen,
        Some(Screen {
            width: 176,
            height: 208
        })
    );
    let names: Vec<&str> = app.classes.keys().map(String::as_str).collect();
    assert_eq!(
        names,
        ["fx/midlet/Board", "fx/midlet/Game", "fx/midlet/Hidden"]
    );
    assert_eq!(app.classes["fx/midlet/Hidden"].0, "res/h.dat");
    assert_eq!(app.resources, ["icon.png", "res/level1.txt"]);
    for c in [
        "java/lang/Object",
        "java/lang/StringBuffer",
        "javax/microedition/lcdui/Canvas",
        "javax/microedition/lcdui/Display",
        "javax/microedition/lcdui/Graphics",
        "javax/microedition/midlet/MIDlet",
    ] {
        assert!(app.platform_classes.contains(c), "{c} missing");
    }
    assert!(!app.platform_classes.contains("fx/midlet/Board"));
}

#[test]
fn the_manifest_alone_describes_the_suite() {
    let app = midlet_app(None).unwrap();
    assert_eq!(
        app.suite.attrs.get("MIDlet-Description"),
        Some(
            "A fixture for relift's Java guest with a description long enough to wrap onto a continuation line"
        )
    );
}

#[test]
fn a_jad_that_renames_the_suite_is_refused() {
    let jad = String::from_utf8(read("midlet.jad"))
        .unwrap()
        .replace("MIDlet-Version: 1.0.2", "MIDlet-Version: 1.0.3");
    match midlet_app(Some(jad.as_bytes())) {
        Err(AppError::Suite(SuiteError::Mismatch { name, .. })) => {
            assert_eq!(name, "MIDlet-Version");
        }
        other => panic!("{other:?}"),
    }
}

#[test]
fn a_jad_with_the_wrong_jar_size_is_refused() {
    let jad = String::from_utf8(read("midlet.jad")).unwrap();
    let jad: String = jad
        .lines()
        .map(|l| {
            if l.starts_with("MIDlet-Jar-Size") {
                "MIDlet-Jar-Size: 12".to_owned()
            } else {
                l.to_owned()
            }
        })
        .collect::<Vec<_>>()
        .join("\n");
    assert!(matches!(
        midlet_app(Some(jad.as_bytes())),
        Err(AppError::Suite(SuiteError::JarSize {
            actual: Some(_),
            ..
        }))
    ));
}

fn section(text: &str) -> relift_java_formats::manifest::Section {
    parse_jad(text.as_bytes()).unwrap()
}

const BASE: &str = "MIDlet-Name: N\nMIDlet-Version: 1.0\nMIDlet-Vendor: V\nMicroEdition-Profile: MIDP-1.0\nMicroEdition-Configuration: CLDC-1.0\n";

#[test]
fn midlet_numbers_must_start_at_one_without_gaps() {
    let gap = section(&format!("{BASE}MIDlet-1: A, , a.A\nMIDlet-3: C, , c.C\n"));
    assert_eq!(
        Suite::merge(&gap, None, None),
        Err(SuiteError::MidletNumbering { missing: 2 })
    );
    let none = section(BASE);
    assert_eq!(
        Suite::merge(&none, None, None),
        Err(SuiteError::MidletNumbering { missing: 1 })
    );
    let two = section(&format!(
        "{BASE}MIDlet-2: B, /b.png, b.B\nMIDlet-1: A, , a.A\n"
    ));
    let suite = Suite::merge(&two, None, None).unwrap();
    assert_eq!(suite.profile, Midp::V1_0);
    assert_eq!(suite.configuration, Cldc::V1_0);
    assert_eq!(suite.midlets[0].class, "a.A");
    assert_eq!(suite.midlets[0].icon, None);
    assert_eq!(suite.midlets[1].icon.as_deref(), Some("/b.png"));
    let bad = section(&format!("{BASE}MIDlet-1: only a name\n"));
    assert!(matches!(
        Suite::merge(&bad, None, None),
        Err(SuiteError::BadMidlet { number: 1, .. })
    ));
}

#[test]
fn the_highest_listed_profile_wins_and_unknown_ones_are_refused() {
    let multi = section(
        &(BASE
            .replace("MIDP-1.0", "MIDP-1.0 MIDP-2.0")
            .replace("CLDC-1.0", "CLDC-1.1")
            + "MIDlet-1: A, , a.A\n"),
    );
    let suite = Suite::merge(&multi, None, None).unwrap();
    assert_eq!(suite.profile, Midp::V2_0);
    assert_eq!(suite.configuration, Cldc::V1_1);
    let unknown = section(&(BASE.replace("MIDP-1.0", "IMP-1.0") + "MIDlet-1: A, , a.A\n"));
    assert!(matches!(
        Suite::merge(&unknown, None, None),
        Err(SuiteError::BadVersion {
            name: "MicroEdition-Profile",
            ..
        })
    ));
    let missing = section("MIDlet-Name: N\nMIDlet-Version: 1\nMIDlet-1: A, , a.A\n");
    assert_eq!(
        Suite::merge(&missing, None, None),
        Err(SuiteError::Missing {
            name: "MIDlet-Vendor"
        })
    );
}

#[test]
fn manifests_and_jads_follow_their_grammars() {
    let m = Manifest::parse(
        b"Manifest-Version: 1.0\r\nMain-Class: a.B\r\nLong: ab\r\n cd\r\n\r\nName: x/Y.class\r\nSHA1-Digest: q\r\n\r\n",
    )
    .unwrap();
    assert_eq!(m.main.get("long"), Some("abcd"));
    assert_eq!(m.main.get("Main-Class"), Some("a.B"));
    assert_eq!(
        m.section("x/Y.class").unwrap().get("SHA1-Digest"),
        Some("q")
    );
    assert_eq!(
        Manifest::parse(b" stray\n"),
        Err(AttrError::StrayContinuation { line: 1 })
    );
    assert_eq!(
        Manifest::parse(b"A: 1\nA: 2\n"),
        Err(AttrError::Duplicate {
            line: 2,
            name: "A".to_owned()
        })
    );
    assert_eq!(
        Manifest::parse(b"A: 1\n\nB: 2\n"),
        Err(AttrError::SectionWithoutName { line: 3 })
    );
    assert_eq!(
        Manifest::parse(b"Bad Name: 1\n"),
        Err(AttrError::BadName {
            line: 1,
            name: "Bad Name".to_owned()
        })
    );
    let jad = parse_jad(b"\xef\xbb\xbfMIDlet-Name:\t Spaced \t\n\nX-Latin: caf\xe9\n").unwrap();
    assert_eq!(jad.get("MIDlet-Name"), Some("Spaced"));
    assert_eq!(jad.get("X-Latin"), Some("caf\u{e9}"));
    assert_eq!(parse_jad(b"novalue\n"), Err(AttrError::NoColon { line: 1 }));
}

#[test]
fn every_fixture_class_parses_at_its_version() {
    let cases = [
        ("ops-v45.jar", 45, 3),
        ("ops-v48.jar", 48, 0),
        ("ops-v49.jar", 49, 0),
        ("midlet.jar", 45, 3),
    ];
    let mut kinds = Vec::new();
    for (name, major, minor) in cases {
        let mut jar = Jar::open(fixture(name)).unwrap();
        let entries = jar.class_entries().unwrap();
        assert!(!entries.is_empty(), "{name}");
        for e in entries {
            let class = ClassFile::parse(&jar.read(&e).unwrap()).unwrap();
            assert_eq!((class.major, class.minor), (major, minor), "{name}:{e}");
            assert!(class.source_file.is_some(), "{name}:{e}");
            for m in &class.methods {
                if let Some(code) = &m.code {
                    assert!(code.frames.is_none(), "{name}:{e} {}", m.name);
                    assert!(!code.lines.is_empty(), "{name}:{e} {}", m.name);
                }
            }
            for c in &class.pool {
                let d = std::mem::discriminant(c);
                if !kinds.contains(&d) {
                    kinds.push(d);
                }
            }
        }
    }
    assert!(kinds.len() >= 11, "only {} kinds of constant", kinds.len());
}

#[test]
fn the_ops_class_reads_its_members_and_constants() {
    let mut jar = Jar::open(fixture("ops-v48.jar")).unwrap();
    let class = ClassFile::parse(&jar.read("fx/Ops.class").unwrap()).unwrap();
    assert_eq!(class.name, "fx/Ops");
    assert_eq!(class.super_name.as_deref(), Some("java/lang/Object"));
    assert_eq!(class.interfaces, ["java/lang/Runnable"]);
    let big = class.fields.iter().find(|f| f.name == "BIG").unwrap();
    let cv = big.constant_value.unwrap();
    assert_eq!(
        class.constant(cv),
        Some(&Constant::Long(0x0123_4567_89ab_cdef))
    );
    assert!(
        class
            .pool
            .contains(&Constant::Utf8("h\u{e9}llo".to_owned()))
    );
    let mix = class.methods.iter().find(|m| m.name == "mix").unwrap();
    assert_eq!(mix.access & 0x0020, 0x0020);
    let code = mix.code.as_ref().unwrap();
    assert!(code.handlers.iter().any(|h| h.catch_type != 0));
    assert!(code.handlers.iter().any(|h| h.catch_type == 0));
    let catch = code.handlers.iter().find(|h| h.catch_type != 0).unwrap();
    assert_eq!(
        class.class_name(catch.catch_type).unwrap(),
        "java/lang/ArithmeticException"
    );
    assert!(class.inner_classes.len() >= 2);
    let run = class.methods.iter().find(|m| m.name == "run").unwrap();
    let code = run.code.as_ref().unwrap();
    let field = u16::from_be_bytes([code.code[1], code.code[2]]);
    assert_eq!(code.code[0], 0xb2);
    assert_eq!(class.member_ref(field).unwrap(), ("fx/Ops", "counter", "I"));
}

fn u16b(v: u16) -> [u8; 2] {
    v.to_be_bytes()
}

fn cldc_class(stack_map: &[u8]) -> Vec<u8> {
    let mut b = vec![0xca, 0xfe, 0xba, 0xbe, 0, 3, 0, 45, 0, 9];
    for s in ["T", "java/lang/Object", "m", "()V", "Code", "StackMap"] {
        b.push(1);
        b.extend(u16b(u16::try_from(s.len()).unwrap()));
        b.extend(s.as_bytes());
        if s == "T" {
            b.extend([7, 0, 1]);
        }
        if s == "java/lang/Object" {
            b.extend([7, 0, 3]);
        }
    }
    b.extend([0, 0x21, 0, 2, 0, 4, 0, 0, 0, 0, 0, 1]);
    b.extend([0, 9, 0, 5, 0, 6, 0, 1]);
    let code = [0x03, 0x3b, 0xa7, 0, 0, 0xb1];
    let mut attr = vec![0, 1, 0, 1];
    attr.extend(u32::try_from(code.len()).unwrap().to_be_bytes());
    attr.extend(code);
    attr.extend([0, 0, 0, 1, 0, 8]);
    attr.extend(u32::try_from(stack_map.len()).unwrap().to_be_bytes());
    attr.extend(stack_map);
    b.extend([0, 7]);
    b.extend(u32::try_from(attr.len()).unwrap().to_be_bytes());
    b.extend(attr);
    b.extend([0, 0]);
    b
}

#[test]
fn the_cldc_stack_map_reads_full_frames() {
    let map = [0, 1, 0, 2, 0, 1, 1, 0, 1, 7, 0, 4];
    let class = ClassFile::parse(&cldc_class(&map)).unwrap();
    let code = class.methods[0].code.as_ref().unwrap();
    let frames = code.frames.as_ref().unwrap();
    assert_eq!(frames.len(), 1);
    assert_eq!(frames[0].offset, 2);
    assert_eq!(frames[0].locals, [VType::Integer]);
    assert_eq!(frames[0].stack, [VType::Object(4)]);
    assert_eq!(class.class_name(4).unwrap(), "java/lang/Object");
    let short = [0, 1, 0, 2, 0, 1, 1, 0, 1, 7, 0];
    assert!(ClassFile::parse(&cldc_class(&short)).is_err());
    let long = [0, 0, 9];
    assert!(matches!(
        ClassFile::parse(&cldc_class(&long)),
        Err(ClassError::AttributeLength { .. })
    ));
}

#[test]
fn malformed_class_files_are_refused_by_name() {
    let good = cldc_class(&[0, 0]);
    ClassFile::parse(&good).unwrap();
    for n in 0..good.len() {
        assert!(ClassFile::parse(&good[..n]).is_err(), "prefix {n} parsed");
    }
    let mut magic = good.clone();
    magic[0] = 0;
    assert_eq!(ClassFile::parse(&magic), Err(ClassError::BadMagic));
    let mut version = good.clone();
    version[7] = 50;
    assert_eq!(
        ClassFile::parse(&version),
        Err(ClassError::Version {
            major: 50,
            minor: 3
        })
    );
    let mut tag = good.clone();
    tag[10] = 2;
    assert_eq!(
        ClassFile::parse(&tag),
        Err(ClassError::BadTag { index: 1, tag: 2 })
    );
    let mut trailing = good.clone();
    trailing.push(0);
    assert_eq!(
        ClassFile::parse(&trailing),
        Err(ClassError::TrailingBytes { count: 1 })
    );
    let mut indy = good;
    indy[10] = 18;
    assert_eq!(
        ClassFile::parse(&indy),
        Err(ClassError::BadTag { index: 1, tag: 18 })
    );
}

#[test]
fn modified_utf8_decodes_nul_and_surrogate_pairs() {
    assert_eq!(decode_modified_utf8(b"a\xc0\x80b").as_deref(), Some("a\0b"));
    assert_eq!(
        decode_modified_utf8(b"\xed\xa0\xbd\xed\xb8\x80").as_deref(),
        Some("\u{1f600}")
    );
    assert_eq!(decode_modified_utf8(b"a\0"), None);
    assert_eq!(decode_modified_utf8(b"\xf0\x9f\x98\x80"), None);
    assert_eq!(decode_modified_utf8(b"\xc3"), None);
}

fn zip_with(names: &[&str]) -> Vec<u8> {
    let mut w = zip::ZipWriter::new(std::io::Cursor::new(Vec::new()));
    let opts =
        zip::write::SimpleFileOptions::default().compression_method(zip::CompressionMethod::Stored);
    for n in names {
        w.start_file(*n, opts).unwrap();
        w.write_all(b"x").unwrap();
    }
    w.finish().unwrap().into_inner()
}

#[test]
fn unsafe_and_missing_entries_are_refused() {
    for bad in ["../evil.class", "/abs.class", "a/../../b", "C:/x"] {
        assert!(
            matches!(
                Jar::from_bytes(zip_with(&[bad])),
                Err(JarError::UnsafeName { .. })
            ),
            "{bad}"
        );
    }
    assert!(matches!(
        Jar::from_bytes(b"not a zip".to_vec()),
        Err(JarError::Zip(_))
    ));
    let mut jar = Jar::from_bytes(zip_with(&["a.txt"])).unwrap();
    assert!(matches!(
        jar.read("b.txt"),
        Err(JarError::MissingEntry { .. })
    ));
    assert_eq!(jar.read("a.txt").unwrap(), b"x");
    assert!(jar.manifest().unwrap().is_none());
    assert!(jar.class_entries().unwrap().is_empty());
    assert!(matches!(
        App::read(jar, None),
        Err(AppError::NotMidletSuite)
    ));
}
