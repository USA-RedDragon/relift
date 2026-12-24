//! Random mutations of synthetic XBEs and XISOs with a fixed-seed
//! xorshift: every parse returns, none panics.

mod common;

use common::*;
use relift_xbox_formats::xbe::Xbe;
use relift_xbox_formats::xdvdfs::{Xiso, parse_dir};
use relift_xbox_formats::{is_xbe, is_xiso};
use std::io::Cursor;

fn mutate(rng: &mut Rng, base: &[u8], hot: &[(usize, usize)]) -> Vec<u8> {
    let mut f = base.to_vec();
    for _ in 0..1 + rng.below(8) {
        let (lo, hi) = hot[rng.below(hot.len())];
        let at = lo + rng.below(hi - lo);
        match rng.below(4) {
            0 => f[at] = rng.next() as u8,
            1 => f[at] ^= 1 << rng.below(8),
            2 => {
                let w = (rng.next() as u32).to_le_bytes();
                let end = (at + 4).min(f.len());
                f[at..end].copy_from_slice(&w[..end - at]);
            }
            _ => f[at] = [0, 0xFF, 0x80, 0x7F][rng.below(4)],
        }
    }
    if rng.below(16) == 0 {
        let n = rng.below(f.len());
        f.truncate(n);
    }
    f
}

#[test]
fn mutated_xbes_never_panic() {
    let base = build_xbe(&spec());
    let hot = [
        (0, 0x178),
        (CERT, CERT + 0xB0),
        (SECTION_HEADERS, SECTION_HEADERS + 3 * 0x38),
        (0x1000, base.len()),
        (0, base.len()),
    ];
    let mut rng = Rng(0x9E37_79B9_7F4A_7C15);
    let mut ok = 0;
    for _ in 0..20_000 {
        let f = mutate(&mut rng, &base, &hot);
        let _ = is_xbe(&f);
        if let Ok(x) = Xbe::parse(&f) {
            ok += 1;
            let _ = x.logo();
            let _ = x.read(x.entry, 64);
            let _ = x.map().flatten(1 << 24);
        }
    }
    assert!(ok > 0);
}

#[test]
fn mutated_xisos_never_panic() {
    let base = build_xiso(&tree());
    let vd = 32 * 2048;
    let hot = [(vd, vd + 0x24), (33 * 2048, base.len())];
    let mut rng = Rng(0x0123_4567_89AB_CDEF);
    for _ in 0..3000 {
        let f = mutate(&mut rng, &base, &hot);
        let _ = is_xiso(&f);
        if let Ok(mut x) = Xiso::open(Cursor::new(f)) {
            if let Ok(all) = x.walk() {
                for (p, e) in all.iter().take(8) {
                    if !e.is_dir() && e.size < 1 << 20 {
                        let _ = x.read_file(p);
                    }
                }
            }
            let _ = x.read_file("media/sub/deep.txt");
        }
    }
}

#[test]
fn random_tables_never_panic() {
    let mut rng = Rng(42);
    for _ in 0..20_000 {
        let len = rng.below(300);
        let t: Vec<u8> = (0..len).map(|_| rng.next() as u8).collect();
        let _ = parse_dir(0, &t);
    }
}
