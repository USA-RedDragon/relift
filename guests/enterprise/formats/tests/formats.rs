//! The Enterprise readers against synthetic files and disks.

use relift_enterprise_formats::Error;
use relift_enterprise_formats::exos::{self, APP_LOAD, Module, ModuleType};
use relift_enterprise_formats::fat::Volume;
use relift_enterprise_formats::reloc;
use relift_enterprise_formats::synth::{self, Stream};

#[test]
fn an_application_program_loads_at_0100() {
    let f = synth::app(300);
    let m = exos::modules(&f).expect("modules");
    assert_eq!(m.len(), 1);
    assert_eq!(m[0].module_type, ModuleType::Application);
    assert_eq!(m[0].size, 300);
    assert_eq!(m[0].body, 16..316);
    assert_eq!(m[0].load(), Some(APP_LOAD));
}

#[test]
fn extensions_then_end_of_file() {
    let mut f = synth::header(6, 4, 0);
    f.extend([1, 2, 3, 4]);
    f.extend(synth::header(7, 3, 0));
    f.extend(Stream::default().byte(0xc3).reloc(0x0010).end());
    f.extend(synth::header(10, 0, 0));
    let m = exos::modules(&f).expect("modules");
    let kinds: Vec<_> = m.iter().map(|m| m.module_type).collect();
    assert_eq!(
        kinds,
        [
            ModuleType::AbsoluteExtension,
            ModuleType::RelocatableExtension,
            ModuleType::EndOfFile
        ]
    );
    assert_eq!(m[0].load(), Some(0xc00a));
    let r = m[1].relocatable.as_ref().expect("decoded");
    assert_eq!(r.image, [0xc3, 0x11, 0x00]);
    assert_eq!(r.relocations, [1]);
}

#[test]
fn user_relocatable_init_offset() {
    let mut f = synth::header(2, 2, 0x0001);
    f.extend(Stream::default().byte(0xc9).byte(0x00).end());
    f.extend(synth::header(10, 0, 0));
    let m: Vec<Module> = exos::modules(&f).expect("modules");
    assert_eq!(m[0].init, Some(1));
    let mut g = synth::header(2, 2, 0xffff);
    g.extend(Stream::default().byte(0xc9).end());
    assert_eq!(exos::modules(&g).expect("modules")[0].init, None);
}

#[test]
fn reloc_pages_and_skips() {
    let bytes = Stream::default()
        .byte(1)
        .page(3)
        .reloc(0x0000)
        .restore()
        .reloc(0x0000)
        .skip(2)
        .byte(9)
        .end();
    let d = reloc::decode(&bytes).expect("a stream");
    assert_eq!(d.image, [1, 0x01, 0xc0, 0x03, 0x00, 0, 0, 9]);
    assert_eq!(d.relocations, [1, 3]);
    assert_eq!(d.consumed, bytes.len());
}

#[test]
fn reloc_errors() {
    assert_eq!(
        reloc::decode(&[0x00]),
        Err(Error::Truncated("relocatable bit stream"))
    );
    assert!(matches!(reloc::decode(&[0xe0]), Err(Error::Unsupported(_))));
}

#[test]
fn ascii_and_cut_files_fail() {
    assert_eq!(exos::modules(&[]), Err(Error::Empty));
    assert!(matches!(
        exos::modules(b"10 PRINT 1"),
        Err(Error::Unsupported(_))
    ));
    let mut f = synth::app(100);
    f.truncate(50);
    assert_eq!(exos::modules(&f), Err(Error::Truncated("module body")));
    assert_eq!(ModuleType::from_byte(4).name(), "bas");
    assert_eq!(ModuleType::from_byte(31).name(), "type-31");
}

#[test]
fn fat_volume_reads_files() {
    let app = synth::app(2000);
    let v = synth::fat_720k(
        true,
        Some("DEMO"),
        &[("GAME.COM", &app), ("A.TXT", b"hello")],
    );
    let vol = Volume::parse(&v).expect("a volume");
    assert!(vol.bpb.from_boot_sector);
    assert!(vol.boot_signature);
    assert_eq!(vol.bpb.sectors, 1440);
    assert_eq!(vol.label.as_deref(), Some("DEMO"));
    let root = vol.root();
    assert_eq!(root.len(), 2);
    assert_eq!(root[0].name, "GAME.COM");
    assert_eq!(root[0].cluster, 2);
    assert_eq!(vol.read(&root[0]).expect("data"), app);
    assert_eq!(vol.read(&root[1]).expect("data"), b"hello");
    assert!(!root[0].is_dir());
}

#[test]
fn fat_volume_without_boot_sector_uses_the_media_byte() {
    let v = synth::fat_720k(false, None, &[("X.COM", &synth::app(10))]);
    let vol = Volume::parse(&v).expect("a volume");
    assert!(!vol.bpb.from_boot_sector);
    assert_eq!(vol.bpb.media, 0xf9);
    assert_eq!(vol.root()[0].size, 26);
    assert!(Volume::parse(&[0u8; 1000]).is_err());
    assert_eq!(Volume::parse(&[]), Err(Error::Empty));
}
