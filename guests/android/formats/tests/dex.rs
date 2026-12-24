use relift_android_formats::dex::{CallSiteArg, DexError, DexFile, HandleTarget, MultiDex};
use std::collections::BTreeMap;

fn fixture(name: &str) -> Vec<u8> {
    let path = format!("{}/tests/fixtures/{name}", env!("CARGO_MANIFEST_DIR"));
    std::fs::read(path).unwrap()
}

fn refresh(bytes: &mut [u8]) {
    let sum = adler2::adler32_slice(&bytes[12..]);
    bytes[8..12].copy_from_slice(&sum.to_le_bytes());
}

fn u32_at(b: &[u8], at: usize) -> usize {
    u32::from_le_bytes([b[at], b[at + 1], b[at + 2], b[at + 3]]) as usize
}

#[test]
fn api26_counts() {
    let d = DexFile::parse(&fixture("fx-api26.dex")).unwrap();
    assert_eq!(d.header.version, 38);
    assert_eq!(d.header.string_ids, 211);
    assert_eq!(d.header.type_ids, 61);
    assert_eq!(d.header.proto_ids, 44);
    assert_eq!(d.header.field_ids, 26);
    assert_eq!(d.header.method_ids, 87);
    assert_eq!(d.header.class_defs, 17);
    assert_eq!(d.classes.len(), 17);
    assert_eq!(d.strings.len(), 211);
    let methods: usize = d.classes.iter().map(|c| c.methods().count()).sum();
    assert_eq!(methods, 68);
    assert!(d.call_sites.is_empty());
}

#[test]
fn api21_counts() {
    let d = DexFile::parse(&fixture("fx-api21.dex")).unwrap();
    assert_eq!(d.header.version, 35);
    assert_eq!(d.classes.len(), 19);
    assert_eq!(d.header.method_ids, 91);
    let methods: usize = d.classes.iter().map(|c| c.methods().count()).sum();
    assert_eq!(methods, 72);
}

#[test]
fn flow_try_catch_code_item() {
    let d = DexFile::parse(&fixture("fx-api26.dex")).unwrap();
    let c = d.class("Lfx/Flow;").unwrap();
    assert_eq!(c.access_flags, 0x11);
    assert_eq!(c.superclass.as_deref(), Some("Ljava/lang/Object;"));
    assert_eq!(c.source_file.as_deref(), Some("Flow.java"));
    let m = c.methods().find(|m| m.name == "tryCatch").unwrap();
    assert_eq!(m.access_flags, 0x9);
    assert_eq!(m.proto.descriptor(), "(Ljava/lang/String;)I");
    assert_eq!(m.proto.shorty, "IL");
    let code = m.code.as_ref().unwrap();
    assert_eq!(
        (code.registers, code.ins, code.outs, code.insns.len()),
        (3, 1, 1, 11)
    );
    assert_eq!(code.tries.len(), 1);
    let t = &code.tries[0];
    assert_eq!((t.start, t.count), (0, 4));
    assert_eq!(
        t.handler.catches,
        vec![
            ("Ljava/lang/NumberFormatException;".to_owned(), 8),
            ("Ljava/lang/RuntimeException;".to_owned(), 5)
        ]
    );
    assert_eq!(t.handler.catch_all, None);
    let lines: Vec<(u32, u32)> = code.lines.iter().map(|l| (l.addr, l.line)).collect();
    assert_eq!(lines, vec![(0, 8), (5, 11), (6, 12), (8, 9), (9, 10)]);
}

#[test]
fn flow_catch_all_handlers() {
    let d = DexFile::parse(&fixture("fx-api26.dex")).unwrap();
    let c = d.class("Lfx/Flow;").unwrap();
    let fin = c.methods().find(|m| m.name == "tryFinally").unwrap();
    let code = fin.code.as_ref().unwrap();
    assert_eq!((code.registers, code.ins, code.outs), (4, 1, 0));
    let t = &code.tries[0];
    assert_eq!((t.start, t.count), (2, 6));
    assert!(t.handler.catches.is_empty());
    assert_eq!(t.handler.catch_all, Some(12));
    let multi = c.methods().find(|m| m.name == "multi").unwrap();
    let h = &multi.code.as_ref().unwrap().tries[0].handler;
    assert_eq!(h.catches.len(), 2);
    assert_eq!(h.catch_all, Some(14));
}

#[test]
fn call_sites_in_custom_dex() {
    let d = DexFile::parse(&fixture("fx-custom.dex")).unwrap();
    assert_eq!(d.header.version, 38);
    assert_eq!(d.classes.len(), 1);
    assert_eq!(d.call_sites.len(), 4);
    assert_eq!(d.method_handles.len(), 5);
    assert!(d.method_handles.iter().all(|h| h.kind == 4));
    assert_eq!(d.method_handles[0].target, HandleTarget::Method(3));
    let cs = &d.call_sites[0];
    assert_eq!(cs.offset, 1718);
    assert_eq!(cs.args.len(), 6);
    assert_eq!(cs.args[0], CallSiteArg::MethodHandle(3));
    assert_eq!(cs.args[1], CallSiteArg::String("applyAsInt".to_owned()));
    assert_eq!(cs.args[2], CallSiteArg::MethodType(6));
    assert_eq!(cs.args[3], CallSiteArg::MethodType(0));
    assert_eq!(cs.args[4], CallSiteArg::MethodHandle(0));
    let concat = &d.call_sites[3];
    assert_eq!(
        concat.args[1],
        CallSiteArg::String("makeConcatWithConstants".to_owned())
    );
    assert_eq!(concat.args[3], CallSiteArg::String("\u{1}\u{1}".to_owned()));
}

#[test]
fn unicode_strings() {
    let d = DexFile::parse(&fixture("fx-api26.dex")).unwrap();
    for want in [
        "h\u{e9}llo w\u{f6}rld",
        "\u{65e5}\u{672c}\u{8a9e}",
        "\u{1f600} \u{1d11e}",
        "a\0b",
        "h\u{e9}llo",
    ] {
        assert!(d.strings.iter().any(|s| s == want), "missing {want:?}");
    }
}

#[test]
fn rejects_every_truncation() {
    let b = fixture("fx-api26.dex");
    for len in (0..b.len()).step_by(37).chain([b.len() - 1]) {
        assert!(DexFile::parse(&b[..len]).is_err(), "len {len}");
    }
    assert!(matches!(
        DexFile::parse(&b[..40]),
        Err(DexError::Truncated { .. })
    ));
}

#[test]
fn rejects_bad_checksum() {
    let mut b = fixture("fx-api26.dex");
    let last = b.len() - 1;
    b[last] ^= 0xff;
    assert!(matches!(
        DexFile::parse(&b),
        Err(DexError::BadChecksum { .. })
    ));
}

#[test]
fn rejects_bad_magic_version_endian() {
    let mut b = fixture("fx-api26.dex");
    b[0] = b'x';
    assert_eq!(DexFile::parse(&b), Err(DexError::BadMagic));
    let mut b = fixture("fx-api26.dex");
    b[5] = b'9';
    assert!(matches!(
        DexFile::parse(&b),
        Err(DexError::UnsupportedVersion(98))
    ));
    let mut b = fixture("fx-api26.dex");
    b[40] = 0x78;
    b[41] = 0x56;
    b[42] = 0x34;
    b[43] = 0x12;
    b[40..44].reverse();
    refresh(&mut b);
    assert!(matches!(
        DexFile::parse(&b),
        Err(DexError::UnsupportedEndian(_))
    ));
}

#[test]
fn rejects_out_of_range_class_index() {
    let mut b = fixture("fx-api26.dex");
    let defs = u32_at(&b, 100);
    b[defs..defs + 4].copy_from_slice(&0xfff0u32.to_le_bytes());
    refresh(&mut b);
    match DexFile::parse(&b) {
        Err(DexError::IndexOutOfRange { index, limit, .. }) => {
            assert_eq!(index, 0xfff0);
            assert_eq!(limit, 61);
        }
        other => panic!("{other:?}"),
    }
}

#[test]
fn rejects_class_data_offset_outside_file() {
    let mut b = fixture("fx-api26.dex");
    let defs = u32_at(&b, 100);
    let len = b.len() as u32;
    b[defs + 24..defs + 28].copy_from_slice(&(len + 100).to_le_bytes());
    refresh(&mut b);
    assert!(matches!(
        DexFile::parse(&b),
        Err(DexError::OffsetOutOfRange { .. })
    ));
}

#[test]
fn rejects_duplicate_class_in_one_file() {
    let mut b = fixture("fx-api26.dex");
    let defs = u32_at(&b, 100);
    let first = b[defs..defs + 4].to_vec();
    b[defs + 32..defs + 36].copy_from_slice(&first);
    refresh(&mut b);
    assert!(matches!(
        DexFile::parse(&b),
        Err(DexError::DuplicateClass { .. })
    ));
}

#[test]
fn multidex_rejects_duplicate_class_across_files() {
    let a = fixture("fx-api26.dex");
    let c = fixture("fx-custom.dex");
    let err = MultiDex::parse(&[("classes.dex", &a), ("classes2.dex", &a)]).unwrap_err();
    assert!(matches!(
        err,
        DexError::DuplicateClass {
            first: 0,
            second: 1,
            ..
        }
    ));
    let err = MultiDex::parse(&[("classes.dex", &a), ("classes2.dex", &c)]).unwrap_err();
    assert!(matches!(err, DexError::DuplicateClass { .. }));
}

#[test]
fn multidex_orders_and_indexes() {
    let a = fixture("fx-api26.dex");
    let o = fixture("fx-api21.dex");
    let mut unique = DexFile::parse(&a).unwrap();
    unique.classes.retain(|c| c.descriptor != "Lfx/Lambdas;");
    let m = MultiDex::parse(&[("classes.dex", &a)]).unwrap();
    assert_eq!(m.files().len(), 1);
    assert_eq!(m.class("Lfx/Flow;").unwrap().0, 0);
    assert!(m.class("Lnope;").is_none());
    assert_eq!(m.classes().count(), 17);
    assert!(MultiDex::parse(&[("classes.dex", &a), ("classes.dex", &o)]).is_err());
    assert!(matches!(
        MultiDex::parse(&[("classes1.dex", &a)]),
        Err(DexError::BadDexName(_))
    ));
}

struct Dumped {
    registers: u16,
    ins: u16,
    outs: u16,
    insns: usize,
    tries: usize,
}

fn parse_dexdump(text: &str) -> BTreeMap<(String, String, String), Dumped> {
    let mut out = BTreeMap::new();
    let mut key: Option<(String, String)> = None;
    let mut cur: Option<((String, String, String), Dumped)> = None;
    let mut class = String::new();
    let value = |line: &str| line.split_once(" : ").map(|x| x.1.trim().to_owned());
    for line in text.lines() {
        let t = line.trim_start();
        if t.starts_with("Class descriptor") {
            class = value(t).unwrap().trim_matches('\'').to_owned();
        } else if t.starts_with("name ") && t.contains(" : '") {
            if let Some((k, d)) = cur.take() {
                out.insert(k, d);
            }
            key = Some((
                class.clone(),
                value(t).unwrap().trim_matches('\'').to_owned(),
            ));
        } else if t.starts_with("type ") && t.contains(" : '") {
            let (c, n) = key.clone().unwrap();
            let ty = value(t).unwrap().trim_matches('\'').to_owned();
            cur = Some((
                (c, n, ty),
                Dumped {
                    registers: u16::MAX,
                    ins: 0,
                    outs: 0,
                    insns: 0,
                    tries: 0,
                },
            ));
        } else if let Some((_, d)) = cur.as_mut() {
            if t.starts_with("registers ") {
                d.registers = value(t).unwrap().parse().unwrap();
            } else if t.starts_with("ins ") {
                d.ins = value(t).unwrap().parse().unwrap();
            } else if t.starts_with("outs ") {
                d.outs = value(t).unwrap().parse().unwrap();
            } else if t.starts_with("insns size") {
                d.insns = value(t)
                    .unwrap()
                    .split(' ')
                    .next()
                    .unwrap()
                    .parse()
                    .unwrap();
            } else if t.starts_with("catches ") {
                d.tries = value(t).unwrap().parse().unwrap_or(0);
            }
        }
    }
    if let Some((k, d)) = cur.take() {
        out.insert(k, d);
    }
    out
}

#[test]
fn matches_dexdump_when_available() {
    let Ok(tool) = std::env::var("RELIFT_DEXDUMP") else {
        return;
    };
    let mut compared = 0;
    for name in ["fx-api26.dex", "fx-api21.dex", "fx-custom.dex"] {
        let path = format!("{}/tests/fixtures/{name}", env!("CARGO_MANIFEST_DIR"));
        let run = relift_proc::command(&tool)
            .arg("-f")
            .arg(&path)
            .output()
            .unwrap();
        assert!(run.status.success());
        let dumped = parse_dexdump(&String::from_utf8_lossy(&run.stdout));
        let d = DexFile::parse(&fixture(name)).unwrap();
        let mut ours = 0;
        for c in &d.classes {
            for m in c.methods() {
                ours += 1;
                let key = (c.descriptor.clone(), m.name.clone(), m.proto.descriptor());
                let Some(want) = dumped.get(&key) else {
                    panic!("{key:?}")
                };
                match &m.code {
                    None => {
                        ours -= 1;
                        assert_eq!(want.registers, u16::MAX, "{key:?}")
                    }
                    Some(code) => {
                        assert_eq!(code.registers, want.registers, "{key:?}");
                        assert_eq!(code.ins, want.ins, "{key:?}");
                        assert_eq!(code.outs, want.outs, "{key:?}");
                        assert_eq!(code.insns.len(), want.insns, "{key:?}");
                        assert_eq!(code.tries.len(), want.tries, "{key:?}");
                    }
                }
            }
        }
        let with_code = dumped.values().filter(|d| d.registers != u16::MAX).count();
        assert_eq!(ours, with_code, "{name}");
        compared += ours;
    }
    assert!(compared > 100);
}
