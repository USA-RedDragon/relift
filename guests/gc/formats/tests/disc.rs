//! A tiny GCM with both a loose and a Yaz0-packed archive member.
use relift_gc_formats::disc::modules;
use std::io::Cursor;
const FILE: &[u8] = include_bytes!("prog/module.rel");
fn set(b: &mut [u8], i: usize, n: usize) {
    b[i..i + 4].copy_from_slice(&(n as u32).to_be_bytes());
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
    d[0x600 + 128 + 16] = 0;
    assert!(modules(&mut Cursor::new(d)).is_err());
}
