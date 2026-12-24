//! The XBE reader on synthetic XBEs from `common::build_xbe`.

mod common;

use common::*;
use relift_xbox_formats::xbe::{Build, Error, Xbe};
use relift_xbox_formats::{is_xbe, is_xiso};

#[test]
fn reads_every_header_field() {
    let s = spec();
    let f = build_xbe(&s);
    assert!(is_xbe(&f));
    assert!(!is_xiso(&f));
    let x = Xbe::parse(&f).expect("an XBE");
    assert_eq!(x.base, BASE);
    assert_eq!(x.size_of_headers, HEADERS);
    assert_eq!(x.size_of_image, 0x4000);
    assert_eq!(x.size_of_image_header, 0x178);
    assert_eq!(x.timestamp, 0x3C00_0000);
    assert_eq!(x.certificate_addr, BASE + CERT as u32);
    assert_eq!(x.section_count, 3);
    assert_eq!(x.section_headers_addr, BASE + SECTION_HEADERS as u32);
    assert_eq!(x.init_flags.0, 5);
    assert!(x.init_flags.mount_utility_drive() && x.init_flags.limit_64_megabytes());
    assert!(!x.init_flags.format_utility_drive() && !x.init_flags.dont_setup_harddisk());
    assert_eq!(x.build, Build::Retail);
    assert_eq!(x.entry, 0x11000);
    assert_eq!(x.entry_raw, 0x11000 ^ 0xA8FC_57AB);
    assert_eq!(x.thunk_raw, 0x12000 ^ 0x5B6D_40B6);
    assert_eq!(x.stack_size, 0x10000);
    assert_eq!(x.pe_heap_reserve, 0x100000);
    assert_eq!(x.pe_heap_commit, 0x1000);
    assert_eq!(x.pe_base, 0x400000);
    assert_eq!(x.pe_size_of_image, 0x5000);
    assert_eq!(x.pe_checksum, 0xC0FFEE);
    assert_eq!(x.pe_timestamp, 0x3BFF_FFFF);
    assert_eq!(
        x.debug_path.as_deref(),
        Some("X:\\synthetic\\build\\test.exe")
    );
    assert_eq!(x.debug_file.as_deref(), Some("test.exe"));
    assert_eq!(x.debug_file_utf16.as_deref(), Some("test.exe"));
    assert_eq!(x.non_kernel_import_addr, 0);
    assert_eq!(x.logo_addr, BASE + LOGO as u32);
    assert_eq!(x.logo_size, LOGO_SIZE as u32);
    let logo = x.logo().expect("logo");
    assert_eq!(logo.len(), LOGO_SIZE);
    assert_eq!(logo[3], 0xF3);
}

#[test]
fn reads_sections_and_maps_them() {
    let s = spec();
    let f = build_xbe(&s);
    let x = Xbe::parse(&f).expect("an XBE");
    let names: Vec<&str> = x.sections.iter().map(|s| s.name.as_str()).collect();
    assert_eq!(names, [".text", ".rdata", ".data"]);
    for (got, want) in x.sections.iter().zip(&s.sections) {
        assert_eq!(got.flags.0, want.flags);
        assert_eq!(got.virtual_addr, want.va);
        assert_eq!(got.virtual_size, want.vsize);
        assert_eq!(got.raw_size as usize, want.data.len());
        assert_eq!(got.digest, want.digest);
        assert_eq!(
            &f[got.raw_addr as usize..][..got.raw_size as usize],
            &want.data[..]
        );
    }
    let t = &x.sections[0];
    assert!(t.flags.executable() && t.flags.preload() && !t.flags.writable());
    assert_eq!(t.name_ref_count, 0);
    assert_eq!(t.head_shared_ref_addr, BASE + 0x900);
    assert_eq!(t.tail_shared_ref_addr, BASE + 0x902);
    let d = &x.sections[2];
    assert!(d.flags.writable() && d.flags.head_page_read_only() && d.flags.tail_page_read_only());
    assert!(!d.flags.inserted_file() && !d.flags.executable());
    assert_eq!(
        x.section_at(0x11001).map(|s| s.name.as_str()),
        Some(".text")
    );
    assert!(x.section_at(0x11200).is_none());

    let img = x.map();
    assert_eq!(img.regions.len(), 4);
    assert_eq!(x.read(BASE, 4).as_deref(), Some(&b"XBEH"[..]));
    assert_eq!(x.read(0x11000, 2).as_deref(), Some(&[0xC3, 0x90][..]));
    assert_eq!(x.read(0x110FF, 4).as_deref(), Some(&[0x90, 0, 0, 0][..]));
    assert_eq!(x.read(0x13010, 2).as_deref(), Some(&[0, 0][..]));
    assert_eq!(x.read(0x11200, 1), None);
    assert_eq!(x.read(0x13FFF, 2), None);
    let (lo, flat) = img.flatten(1 << 20).expect("flat");
    assert_eq!(lo, BASE);
    assert_eq!(flat.len(), 0x4000);
    assert_eq!(flat[0x1000], 0xC3);
    assert_eq!(flat[0x3000], 0x5A);
}

#[test]
fn reads_the_certificate_without_keys() {
    let x = Xbe::parse(&build_xbe(&spec())).expect("an XBE");
    let c = &x.certificate;
    assert_eq!(c.size, 0x1D0);
    assert_eq!(c.timestamp, 0x3C00_0001);
    assert_eq!(c.title_id, 0x5445_0001);
    assert_eq!(c.title_name, "Synthetic Test Title");
    assert_eq!(c.title_name_raw[0], u16::from(b'S'));
    assert_eq!(c.title_name_raw[20], 0);
    assert_eq!(c.alt_title_ids[0], 0x100);
    assert_eq!(c.alt_title_ids[15], 0x10F);
    assert_eq!(c.allowed_media, 0x8000_0007);
    assert_eq!(c.game_region, 1);
    assert_eq!(c.game_ratings, 2);
    assert_eq!(c.disk_number, 1);
    assert_eq!(c.version, 3);
    assert!(!format!("{c:?}").contains("170"));
}

#[test]
fn reads_tls_thunks_and_libraries() {
    let x = Xbe::parse(&build_xbe(&spec())).expect("an XBE");
    let t = x.tls.as_ref().expect("TLS");
    assert_eq!(t.addr, 0x12100);
    assert_eq!(t.raw_data_start, 0x12300);
    assert_eq!(t.raw_data_end, 0x12310);
    assert_eq!(t.index_addr, 0x13000);
    assert_eq!(t.callbacks_addr, 0x12200);
    assert_eq!(t.callbacks, [0x11010, 0x11020]);
    assert_eq!(t.zero_fill_size, 0x40);
    assert_eq!(t.characteristics, 0);
    assert_eq!(
        x.read(t.raw_data_start, 16).as_deref(),
        Some(&b"tls-template-16b"[..])
    );

    assert_eq!(x.thunks.addr, 0x12000);
    assert_eq!(x.thunks.ordinals, [1, 0x31, 0xBB, 0x42]);
    assert_eq!(x.thunks.slots, [0x12000, 0x12004, 0x12008, 0x1200C]);

    let names: Vec<String> = x.libraries.iter().map(|l| l.name()).collect();
    assert_eq!(names, ["XAPILIB", "XBOXKRNL", "D3D8"]);
    let l = x.libraries[0];
    assert_eq!((l.major, l.minor, l.build), (1, 0, 5849));
    assert_eq!(l.qfe(), 1);
    assert_eq!(l.approved(), 2);
    assert!(!l.debug_build());
    assert!(x.libraries[1].debug_build());
    assert_eq!(
        x.kernel_library.map(|l| l.name()).as_deref(),
        Some("XBOXKRNL")
    );
    assert_eq!(x.xapi_library.map(|l| l.name()).as_deref(), Some("XAPILIB"));
}

#[test]
fn tells_debug_from_retail() {
    let mut s = spec();
    s.entry_key = 0x9485_9D4B;
    s.thunk_key = 0xEFB1_F152;
    let x = Xbe::parse(&build_xbe(&s)).expect("a debug XBE");
    assert_eq!(x.build, Build::Debug);
    assert_eq!(x.entry, 0x11000);
    assert_eq!(x.thunks.ordinals.len(), 4);
}

#[test]
fn tls_is_optional() {
    let mut s = spec();
    s.tls_addr = 0;
    let x = Xbe::parse(&build_xbe(&s)).expect("an XBE");
    assert!(x.tls.is_none());
}

#[test]
fn rejects_malformed_files() {
    let f = build_xbe(&spec());
    assert_eq!(Xbe::parse(&f[..0x100]), Err(Error::Short(0x100)));
    let mut bad = f.clone();
    bad[0] = b'Y';
    assert_eq!(Xbe::parse(&bad), Err(Error::Magic));
    let mut s = spec();
    s.entry_key = 0x1234_5678;
    assert_eq!(
        Xbe::parse(&build_xbe(&s)),
        Err(Error::Entry(0x11000 ^ 0x1234_5678))
    );
    let mut s = spec();
    s.sections[1].va = 0x11100;
    assert!(matches!(
        Xbe::parse(&build_xbe(&s)),
        Err(Error::Overlap(..))
    ));
    let mut s = spec();
    s.sections[1].data[4..8].copy_from_slice(&0x31u32.to_le_bytes());
    assert_eq!(
        Xbe::parse(&build_xbe(&s)),
        Err(Error::Thunk {
            slot: 0x12004,
            value: 0x31
        })
    );
    assert!(matches!(
        Xbe::parse(&f[..f.len() - 1]),
        Err(Error::SectionOutside(2))
    ));
}
