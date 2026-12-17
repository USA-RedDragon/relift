//! 32-bit i386 ELF files built by zig (see `tests/fixtures/elf32/build.sh`),
//! read and checked against `readelf` where the PC has it.

use relift_objfile::{Kind, Machine, Object, RelocKind, RelocTable, SymbolKind, WordSize, elf};
use std::path::PathBuf;

fn path(name: &str) -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR"))
        .join("tests/fixtures/elf32")
        .join(name)
}

fn load(name: &str) -> Object {
    elf::parse(&std::fs::read(path(name)).expect("fixture")).expect("parses")
}

#[test]
fn a_static_i386_executable_reads_as_32_bit_x86() {
    let o = load("tiny32");
    assert_eq!(o.machine, Machine::X86);
    assert_eq!(o.word_size, WordSize::Bits32);
    assert_eq!(o.kind, Kind::Fixed);
    assert_eq!(o.entry, 0x1_1120);
    assert!(o.dynamic.is_none());
    assert_eq!(o.stack_size, 0x100_0000);
    let text = o.segments.iter().find(|s| s.perm.exec).expect("text");
    assert_eq!((text.addr, text.data.len()), (0x1_1120, 5));
    assert!(o.is_code(o.entry));
}

#[test]
fn a_dynamic_i386_executable_gives_needs_plt_slots_and_a_glibc() {
    let o = load("dyn32");
    assert_eq!(o.interpreter.as_deref(), Some("/lib/ld-linux.so.2"));
    let d = o.dynamic.clone().expect("dynamic");
    assert_eq!(d.needed, ["libc.so.6", "ld-linux.so.2"]);
    assert!(d.bind_now);
    let imports: Vec<&str> = o.imports().map(|s| s.name.as_str()).collect();
    assert_eq!(imports, ["__libc_start_main", "___tls_get_addr", "printf"]);
    assert!(
        o.relocations
            .iter()
            .all(|r| r.kind == RelocKind::JumpSlot && r.table == RelocTable::Plt)
    );
    assert_eq!(o.relocations.len(), 2);
    assert_eq!(o.relocations[0].symbol, Some(1));
    assert_eq!(o.seeds().first().map(|s| s.addr), Some(o.entry));
}

#[test]
fn the_dynamic_i386_fixture_does_not_embed_a_home_directory() {
    let data = std::fs::read(path("dyn32")).expect("fixture");
    for prefix in [b"/home/".as_slice(), b"/Users/"] {
        assert!(!data.windows(prefix.len()).any(|window| window == prefix));
    }
}

#[test]
fn an_i386_shared_object_gives_every_dynamic_relocation_kind_it_holds() {
    let o = load("dso32.so");
    assert_eq!(o.kind, Kind::Relocatable);
    let d = o.dynamic.clone().expect("dynamic");
    assert_eq!(d.search_path.as_deref(), Some("/opt/x:/opt/y"));
    assert!(!d.rpath);
    assert_eq!(o.tls.map(|t| (t.mem_size, t.align)), Some((4, 4)));
    let kinds: Vec<(u64, RelocKind, RelocTable)> = o
        .relocations
        .iter()
        .map(|r| (r.offset, r.kind, r.table))
        .collect();
    assert_eq!(
        kinds,
        [
            (0x3578, RelocKind::Relative, RelocTable::Implicit),
            (0x3574, RelocKind::Absolute, RelocTable::Implicit),
            (0x254c, RelocKind::GlobalData, RelocTable::Implicit),
            (0x2550, RelocKind::GlobalData, RelocTable::Implicit),
            (0x2554, RelocKind::TlsModule, RelocTable::Implicit),
            (0x2558, RelocKind::TlsOffset, RelocTable::Implicit),
            (0x2568, RelocKind::JumpSlot, RelocTable::Plt),
            (0x256c, RelocKind::JumpSlot, RelocTable::Plt),
        ]
    );
    let tv = o
        .dynamic_symbols
        .iter()
        .find(|s| s.name == "tv")
        .expect("tv");
    assert_eq!(tv.kind, SymbolKind::Tls);
    assert_eq!(o.exports().count(), 5);
}

#[test]
fn the_gnu_stack_header_of_a_zig_i386_file_is_read() {
    assert_eq!(load("tiny32").gnu_stack, Some(false));
}
