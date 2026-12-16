//! A tiny GCM with both a loose and a Yaz0-packed archive member.
use relift_gc_formats::disc::{lz11, modules};
use std::io::Cursor;
const FILE: &[u8] = include_bytes!("prog/module.rel");
fn set(b: &mut [u8], i: usize, n: usize) {
    b[i..i + 4].copy_from_slice(&(n as u32).to_be_bytes());
}
#[test]
fn nod_rejects_wii_before_reading_partitions() {
    use nod::read::DiscReader;
    let mut d = image();
    set(&mut d, 0x18, 0x5d1c_9ea3);
    let err = DiscReader::new_from_cloneable_read(Cursor::new(d), &Default::default())
        .err()
        .expect("Wii is disabled");
    assert!(err.to_string().contains("Wii support is disabled"), "{err}");
}

#[test]
fn identifies_gamecube_not_wii() {
    use relift_gc_formats::disc::is_gamecube;
    let mut header = [0; 32];
    set(&mut header, 0x1c, 0xc233_9f3d);
    assert!(is_gamecube(&header));
    assert!(!is_gamecube(&header[..31]));
    set(&mut header, 0x18, 0x5d1c_9ea3);
    assert!(!is_gamecube(&header));
    assert!(!is_gamecube(&[0; 32]));
}

#[test]
fn probes_disc_containers_by_content_and_rejects_wii() -> std::io::Result<()> {
    use relift_gc_formats::disc::{is_disc, open};
    use std::io::Read;
    let dir = std::env::temp_dir().join(format!("gc-formats-{}", std::process::id()));
    std::fs::create_dir(&dir)?;
    let path = dir.join("test.bin");
    for magic in [
        b"RVZ\x01",
        b"CISO",
        b"WIA\x01",
        b"WBFS",
        b"\x01\xc0\x0b\xb1",
        b"\xae\x0f\x38\xa2",
        b"EGGS",
    ] {
        let mut header = [0; 32];
        header[..4].copy_from_slice(magic);
        relift_cache::write_if_changed(&path, &header)?;
        assert!(is_disc(&path), "{magic:?}");
        assert!(open(&path).is_err());
    }
    let mut d = image();
    relift_cache::write_if_changed(&path, &d)?;
    assert!(is_disc(&path));
    let mut iso = Vec::new();
    open(&path)?.read_to_end(&mut iso)?;
    assert_eq!(iso, d);
    set(&mut d, 0x18, 0x5d1c_9ea3);
    relift_cache::write_if_changed(&path, &d)?;
    assert!(!is_disc(&path));
    assert!(open(&path).is_err());
    std::fs::remove_file(path)?;
    std::fs::remove_dir(dir)
}

fn image() -> Vec<u8> {
    let mut d = vec![0; 0x3000];
    d[..6].copy_from_slice(b"TEST01");
    d[7] = 2;
    d[32..37].copy_from_slice(b"Title");
    set(&mut d, 0x1c, 0xc233_9f3d);
    set(&mut d, 0x420, 0x2800);
    set(&mut d, 0x2450, 0x8120_0000);
    set(&mut d, 0x2454, 4);
    set(&mut d, 0x2458, 8);
    d[0x2460..0x246c].copy_from_slice(b"body+trailer");
    let dol = &mut d[0x2800..];
    set(dol, 0, 0x100);
    set(dol, 0x48, 0x8000_4000);
    set(dol, 0x90, 4);
    set(dol, 0xe0, 0x8000_4000);
    set(dol, 0x44, 0x120);
    set(dol, 0x8c, 0x8000_5000);
    set(dol, 0xd4, 4);
    set(dol, 0x120, 42);
    d
}

#[test]
fn reads_apploader_header() {
    use relift_gc_formats::disc::Apploader;
    let d = image();
    let loader = Apploader::parse(&d[0x2440..0x2460]).unwrap();
    assert_eq!(loader.entry, 0x8120_0000);
    assert_eq!(loader.body_size, 4);
    assert_eq!(loader.trailer_size, 8);
    assert!(Apploader::parse(&d[0x2440..0x245f]).is_err());
}

#[test]
fn extracts_only_boot_extents() {
    let d = image();
    let boot = relift_gc_formats::disc::boot(&mut Cursor::new(&d)).unwrap();
    assert_eq!(boot.title_id, "TEST01");
    assert_eq!(boot.title, "Title");
    assert_eq!(boot.version, 2);
    assert_eq!(boot.apploader, d[0x2440..0x246c]);
    assert_eq!(boot.dol, d[0x2800..0x2924]);
}

#[test]
fn rejects_broken_boot_extents() {
    use relift_gc_formats::disc::boot;
    let d = image();
    assert!(boot(&mut Cursor::new(&d[..0x2923])).is_err());
    for (offset, value) in [
        (0x1c, 0),
        (0x420, 0xffff_ffff),
        (0x28e0, 0),
        (0x28d4, 0xffff_ffff),
        (0x2458, 0xffff_ffff),
        (0x2454, 0),
        (0x2458, 0x400),
    ] {
        let mut bad = d.clone();
        set(&mut bad, offset, value);
        assert!(
            boot(&mut Cursor::new(bad)).is_err(),
            "{offset:#x}={value:#x}"
        );
    }
}

#[test]
fn finds_all_modules() {
    let mut d = vec![0; 0x800];
    set(&mut d, 0x424, 0x440);
    set(&mut d, 0x428, 0x40);
    let t = &mut d[0x440..];
    set(t, 8, 3);
    set(t, 16, 0x500);
    set(t, 20, FILE.len());
    set(t, 24, 6);
    set(t, 28, 0x600);
    set(t, 32, 0x200);
    t[36..48].copy_from_slice(b"a.REL\0b.arc\0");
    d[0x500..][..FILE.len()].copy_from_slice(FILE);
    let a = &mut d[0x600..];
    a[..4].copy_from_slice(b"RARC");
    set(a, 4, 0x200);
    set(a, 8, 32);
    set(a, 12, 96);
    set(a, 40, 1);
    set(a, 44, 32);
    set(a, 48, 6);
    set(a, 52, 64);
    a[68] = 1;
    a[96..102].copy_from_slice(b"b.rel\0");
    let mut f = FILE.to_vec();
    f[3] = 8;
    f[0x83] = 8;
    let mut y = vec![0; 16];
    y[..4].copy_from_slice(b"Yaz0");
    set(&mut y, 4, f.len());
    for c in f.chunks(8) {
        y.push(255);
        y.extend(c);
    }
    set(a, 76, y.len());
    a[128..][..y.len()].copy_from_slice(&y);
    let files = modules(&mut Cursor::new(&d)).unwrap();
    assert_eq!(files[&7], FILE);
    assert_eq!(files[&8], f);
    set(&mut d, 0x18, 0x5d1c_9ea3);
    set(&mut d, 0x424, 0x440 / 4);
    set(&mut d, 0x428, 0x40 / 4);
    set(&mut d, 0x450, 0x500 / 4);
    set(&mut d, 0x45c, 0x600 / 4);
    assert_eq!(modules(&mut Cursor::new(&d)).unwrap(), files);
    d[0x600 + 128 + 16] = 0;
    assert!(modules(&mut Cursor::new(d)).is_err());
}
/// Nintendo's LZ77 type 0x11: a literal flag bit, and references of 2, 3
/// and 4 bytes (lengths 3..16, 17..272, 273..65808; distance 1..4096).
#[test]
fn unpacks_lz11() {
    let short = [0x11, 9, 0, 0, 0b0001_0000, b'x', b'y', b'z', 0x50, 0x02];
    assert_eq!(lz11(&short).unwrap(), b"xyzxyzxyz");
    let middle = [
        0x11,
        24,
        0,
        0,
        0b0001_0000,
        b'a',
        b'b',
        b'c',
        0x00,
        0x40,
        0x02,
    ];
    assert_eq!(lz11(&middle).unwrap(), b"abc".repeat(8));
    let long = [0x11, 18, 1, 0, 0b0100_0000, b'q', 0x10, 0, 0, 0];
    assert_eq!(lz11(&long).unwrap(), vec![b'q'; 274]);
    // A reference before the start, a stream cut short, another type.
    assert!(lz11(&[0x11, 3, 0, 0, 0b1000_0000, 0x20, 0x05]).is_err());
    assert!(lz11(&short[..7]).is_err());
    assert!(lz11(&[0x10, 0, 0, 0]).is_err());
}

/// Retail-style loose modules: `rels/<name>.rel.LZ`, LZ11 packed, on a Wii
/// disc with word-addressed FST offsets.
#[test]
fn finds_lz11_packed_loose_modules_on_a_wii_disc() {
    let mut f = FILE.to_vec();
    f[3] = 9;
    f[0x83] = 9;
    let mut z = vec![0x11];
    z.extend(&(f.len() as u32).to_le_bytes()[..3]);
    for c in f.chunks(8) {
        z.push(0);
        z.extend(c);
    }
    let mut d = vec![0; 0x800 + z.len()];
    set(&mut d, 0x18, 0x5d1c_9ea3);
    set(&mut d, 0x424, 0x440 / 4);
    set(&mut d, 0x428, 0x40 / 4);
    let t = &mut d[0x440..];
    set(t, 8, 2);
    set(t, 16, 0x800 / 4);
    set(t, 20, z.len());
    t[24..34].copy_from_slice(b"c.rel.LZ\0\0");
    d[0x800..].copy_from_slice(&z);
    let files = modules(&mut Cursor::new(&d)).unwrap();
    assert_eq!(files.keys().copied().collect::<Vec<_>>(), [9]);
    assert_eq!(files[&9], f);
}
