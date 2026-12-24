//! The fat hello world built on a Mac (`tests/fixtures/macho`), read and
//! checked against what Apple's `dyld_info`, `nm` and `otool` say of it.

use relift_objfile::macho::{self, Fixup};
use relift_objfile::{Format, Kind, Machine, RelocKind};
use std::path::PathBuf;

fn bytes() -> Vec<u8> {
    std::fs::read(PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("tests/fixtures/macho/hello"))
        .expect("fixture")
}

#[test]
fn the_fat_file_holds_an_x86_64_and_an_arm64_slice() {
    let b = bytes();
    assert!(macho::is_fat(&b));
    assert!(!macho::is_macho(&b));
    let s = macho::fat_slices(&b).expect("slices");
    let names: Vec<String> = s.iter().map(macho::Slice::arch_name).collect();
    assert_eq!(names, ["x86_64", "arm64"]);
    assert_eq!((s[0].offset, s[0].size), (4096, 8528));
    assert_eq!((s[1].offset, s[1].size), (16384, 33512));
    let thin = macho::thin_files(&b).expect("thin");
    assert!(thin.iter().all(|(_, t)| macho::is_macho(t)));
}

fn slice(arch: &str) -> macho::MachO {
    let b = bytes();
    let (_, t) = macho::thin_files(&b)
        .expect("thin")
        .into_iter()
        .find(|(s, _)| s.arch_name() == arch)
        .expect("slice");
    macho::parse_macho(t).expect("parses")
}

#[test]
fn large_input_fat_slice_table_is_bounded_by_the_file() {
    let mut bytes = bytes();
    bytes[4..8].copy_from_slice(&64u32.to_be_bytes());
    for i in 2..64 {
        bytes.copy_within(8..28, 8 + i * 20);
    }
    assert_eq!(macho::thin_files(&bytes).unwrap().len(), 64);
    assert!(macho::thin_files(&bytes[..28]).is_err());
}

#[test]
fn large_input_walks_the_entire_export_trie() {
    let mut m = slice("arm64");
    let mut trie = Vec::new();
    for i in 1..=1 << 22 {
        let next = i * 7usize;
        trie.extend([0, 1, 0]);
        for shift in [0, 7, 14, 21] {
            let high = if shift == 21 { 0 } else { 0x80 };
            trie.push(((next >> shift) as u8 & 0x7f) | high);
        }
    }
    trie.extend([2, 0, 9, 0]);
    m.exports_trie = Some((0, trie.len() as u64));
    let symbols = m.exports(trie.as_slice());
    assert_eq!(symbols.len(), 1);
    assert_eq!(symbols[0].1, Some(m.header_address() + 9));
}

#[test]
fn each_slice_reads_as_apples_tools_list_it() {
    for (arch, machine, main, got, text) in [
        (
            "arm64",
            Machine::Aarch64,
            0x1_0000_0460,
            0x1_0000_4000,
            0x4000,
        ),
        (
            "x86_64",
            Machine::X86_64,
            0x1_0000_0470,
            0x1_0000_1000,
            0x1000,
        ),
    ] {
        let m = slice(arch);
        let o = &m.object;
        assert_eq!(o.format, Format::MachO);
        assert_eq!(o.machine, machine);
        assert_eq!(o.kind, Kind::Relocatable);
        assert_eq!(m.file_type, macho::MH_EXECUTE);
        assert_eq!(o.entry, main, "{arch}");
        assert!(o.is_code(o.entry));
        assert_eq!(m.function_starts, [main]);
        assert_eq!(m.header_address(), 0x1_0000_0000);
        let segs: Vec<(&str, u64, u64)> = m
            .segment_commands
            .iter()
            .map(|s| (s.name.as_str(), s.vmaddr, s.vmsize))
            .collect();
        assert_eq!(
            segs,
            [
                ("__PAGEZERO", 0, 0x1_0000_0000),
                ("__TEXT", 0x1_0000_0000, text),
                ("__DATA_CONST", 0x1_0000_0000 + text, text),
                ("__LINKEDIT", 0x1_0000_0000 + 2 * text, text),
            ]
        );
        assert_eq!(o.segments.len(), 3, "__PAGEZERO maps nothing");
        assert_eq!(
            o.dynamic.as_ref().expect("dylibs").needed,
            ["/usr/lib/libSystem.B.dylib"]
        );
        assert_eq!(o.interpreter.as_deref(), Some("/usr/lib/dyld"));
        let imports: Vec<&str> = m.imports.iter().map(|i| i.name.as_str()).collect();
        assert_eq!(imports, ["___stderrp", "_fputs", "_printf"]);
        assert!(m.imports.iter().all(|i| i.ordinal == 1));
        let binds: Vec<(u64, u32)> = m
            .fixups
            .iter()
            .map(|f| match *f {
                Fixup::Bind { at, import, .. } => (at, import),
                Fixup::Rebase { .. } => panic!("no rebases in {arch}"),
            })
            .collect();
        assert_eq!(binds, [(got, 0), (got + 8, 1), (got + 16, 2)]);
        let r = &o.relocations[1];
        assert_eq!(r.kind, RelocKind::JumpSlot);
        assert_eq!(
            o.relocation_symbol(r).map(|s| s.name.as_str()),
            Some("_fputs")
        );
        let mut syms: Vec<(&str, u64, bool)> = o
            .symbols
            .iter()
            .map(|s| (s.name.as_str(), s.value, s.defined))
            .collect();
        syms.sort_unstable();
        assert_eq!(
            syms,
            [
                ("___stderrp", 0, false),
                ("__mh_execute_header", 0x1_0000_0000, true),
                ("_fputs", 0, false),
                ("_main", main, true),
                ("_printf", 0, false),
            ]
        );
        let exports: Vec<(String, Option<u64>)> = m
            .exports(&bytes()[..])
            .into_iter()
            .map(|(n, a, _)| (n, a))
            .collect();
        assert!(exports.is_empty(), "the trie's offsets are the slice's own");
        let b = bytes();
        let (s, t) = macho::thin_files(&b)
            .expect("thin")
            .into_iter()
            .find(|(s, _)| s.arch_name() == arch)
            .expect("slice");
        assert_eq!(s.arch_name(), arch);
        let exports: Vec<(String, Option<u64>)> =
            m.exports(t).into_iter().map(|(n, a, _)| (n, a)).collect();
        assert_eq!(
            exports,
            [
                ("__mh_execute_header".to_string(), Some(0x1_0000_0000)),
                ("_main".to_string(), Some(main)),
            ]
        );
    }
}

#[test]
fn a_chained_pointer_of_each_format_decodes() {
    let (f, next) = macho::decode_chained(6, 0x0010_0000_0000_4000, 0x1_0000_0000, 0x10);
    assert_eq!(next, 2);
    assert_eq!(
        f,
        Fixup::Rebase {
            at: 0x10,
            target: 0x1_0000_4000,
            auth: None
        }
    );
    let auth = (1u64 << 63) | (2u64 << 49) | (1 << 48) | (0x1234 << 32) | 0x80;
    let (f, next) = macho::decode_chained(1, auth, 0x1_0000_0000, 0);
    assert_eq!(next, 0);
    assert_eq!(
        f,
        Fixup::Rebase {
            at: 0,
            target: 0x1_0000_0080,
            auth: Some((2, true, 0x1234))
        }
    );
    let bind = (1u64 << 62) | (((-4i64) as u64 & 0x7_ffff) << 32) | 7;
    let (f, _) = macho::decode_chained(1, bind, 0, 0);
    assert_eq!(
        f,
        Fixup::Bind {
            at: 0,
            import: 7,
            addend: -4,
            auth: None
        }
    );
}

fn header_with(cmds: &[Vec<u8>]) -> Vec<u8> {
    let size: usize = cmds.iter().map(Vec::len).sum();
    let mut h = Vec::new();
    for w in [
        0xfeed_facfu32,
        macho::CPU_TYPE_ARM64,
        0,
        macho::MH_EXECUTE,
        cmds.len() as u32,
        size as u32,
        0,
        0,
    ] {
        h.extend(w.to_le_bytes());
    }
    for c in cmds {
        h.extend(c);
    }
    h
}

fn command(cmd: u32, words: &[u32]) -> Vec<u8> {
    let mut c = Vec::new();
    c.extend(cmd.to_le_bytes());
    c.extend(((words.len() as u32 + 2) * 4).to_le_bytes());
    for w in words {
        c.extend(w.to_le_bytes());
    }
    c
}

#[test]
fn encryption_info_and_version_min_are_read() {
    let m = macho::parse_macho(&header_with(&[
        command(0x2c, &[16384, 4096, 1, 0]),
        command(0x25, &[0x000d_0000, 0x000e_0000]),
    ]))
    .expect("parses");
    assert_eq!(m.encryption, Some((16384, 4096, 1)));
    assert_eq!(m.version_min, Some((2, 0x000d_0000, 0x000e_0000)));
    assert_eq!(m.build_version, None);
}
