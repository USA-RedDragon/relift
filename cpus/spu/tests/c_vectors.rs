//! The generated header lists, per single-precision vector, op, a, b, c, i8, flags
//! (bits 35 to 32) and result, and per double-precision vector op, a, b, c, rn,
//! flags (bits 69 to 64) and result.
//!
//! The vectors of runtime/cpus/spu/tests/fpvec.h: calls of the two floating-point
//! intrinsics with the results `fpcore.rs` gives, which the C port in
//! runtime/cpus/spu/fpcore.c must reproduce bit for bit. The operands are the
//! edge cases and a fixed pseudo-random stream of every operation, and lanes
//! of the console's probe records (`tests/console`, Rebug 4.81.2 REX), whose
//! results `console.rs` proves the model reproduces. The test fails when the
//! committed header differs; `RELIFT_BLESS=1` rewrites it.

use relift_cpu_spu::fpcore;
use std::fmt::Write;

struct Rng(u64);

impl Rng {
    fn next(&mut self) -> u64 {
        self.0 ^= self.0 << 13;
        self.0 ^= self.0 >> 7;
        self.0 ^= self.0 << 17;
        self.0
    }
}

const SINGLES: [u32; 24] = [
    0x0000_0000,
    0x8000_0000,
    0x0000_0001,
    0x007F_FFFF,
    0x0080_0000,
    0x8080_0000,
    0x3F80_0000,
    0xBF80_0000,
    0x4000_0000,
    0x7F7F_FFFF,
    0x7F80_0000,
    0xFF80_0000,
    0x7FFF_FFFF,
    0xFFFF_FFFF,
    0x7FC0_0000,
    0x7FFF_FFFE,
    0x4B00_0000,
    0x4EFF_FFFF,
    0x4F00_0000,
    0x5F00_0000,
    0x1234_5678,
    0x3F00_0001,
    0x00FF_FFFF,
    0xC2B4_0000,
];

const DOUBLES: [u64; 24] = [
    0,
    1 << 63,
    1,
    0x000F_FFFF_FFFF_FFFF,
    0x0010_0000_0000_0000,
    0x3FF0_0000_0000_0000,
    0xBFF0_0000_0000_0000,
    0x4000_0000_0000_0000,
    0x7FEF_FFFF_FFFF_FFFF,
    0x7FF0_0000_0000_0000,
    0xFFF0_0000_0000_0000,
    0x7FF8_0000_0000_0000,
    0x7FF0_0000_0000_0001,
    0xFFFF_FFFF_FFFF_FFFF,
    0x3FF0_0000_0000_0001,
    0x4330_0000_0000_0000,
    0x47EF_FFFF_E000_0000,
    0x47F0_0000_0000_0000,
    0x36A0_0000_0000_0000,
    0x3810_0000_0000_0000,
    0x380F_FFFF_E000_0000,
    0x47EF_FFFF_F000_0000,
    0x0123_4567_89AB_CDEF,
    0x7FE0_0000_0000_0000,
];

fn single(r: &mut Rng) -> u32 {
    match r.next() % 4 {
        0 => SINGLES[(r.next() % 24) as usize],
        1 => (r.next() as u32) & 0x807F_FFFF | (((r.next() % 40) as u32 + 110) << 23),
        _ => r.next() as u32,
    }
}

fn double(r: &mut Rng) -> u64 {
    match r.next() % 4 {
        0 => DOUBLES[(r.next() % 24) as usize],
        1 => r.next() & 0x800F_FFFF_FFFF_FFFF | ((r.next() % 80 + 980) << 52),
        _ => r.next(),
    }
}

struct Out {
    text: String,
    singles: usize,
    doubles: usize,
}

impl Out {
    fn single(&mut self, op: u8, a: u32, b: u32, c: u32, i8: u8) {
        let v = fpcore::eval(op, a, b, c, i8);
        writeln!(
            self.text,
            "    {{ {op}, 0x{a:08X}u, 0x{b:08X}u, 0x{c:08X}u, {i8}, 0x{:X}u, 0x{:08X}u }},",
            (v >> 32) as u32,
            v as u32
        )
        .unwrap();
        self.singles += 1;
    }

    fn double(&mut self, op: u8, a: u64, b: u64, c: u64, rn: u8) {
        let v = fpcore::eval_double(op, a, b, c, rn);
        writeln!(
            self.text,
            "    {{ {op}, 0x{a:016X}ull, 0x{b:016X}ull, 0x{c:016X}ull, {rn}, 0x{:X}u, 0x{:016X}ull }},",
            (v >> 64) as u32,
            v as u64
        )
        .unwrap();
        self.doubles += 1;
    }
}

struct Record {
    tag: u8,
    extra: u8,
    words: Vec<u32>,
}

fn fixture(name: &str) -> Vec<Record> {
    let path = format!("{}/tests/console/{name}", env!("CARGO_MANIFEST_DIR"));
    let packed = std::fs::read(path).expect("the console fixture");
    let raw = zstd::decode_all(&packed[..]).expect("decompresses");
    let mut out = Vec::new();
    let mut at = 0;
    while at < raw.len() {
        let n = usize::from(u16::from_be_bytes([raw[at + 2], raw[at + 3]]));
        let words = raw[at + 4..at + 4 + 4 * n]
            .chunks(4)
            .map(|c| u32::from_be_bytes(c.try_into().unwrap()))
            .collect();
        out.push(Record {
            tag: raw[at],
            extra: raw[at + 1],
            words,
        });
        at += 4 + 4 * n;
    }
    out
}

fn dword(w: &[u32], j: usize) -> u64 {
    u64::from(w[2 * j]) << 32 | u64::from(w[2 * j + 1])
}

fn vectors() -> String {
    let mut r = Rng(0x9E37_79B9_7F4A_7C15);
    let mut o = Out {
        text: String::new(),
        singles: 0,
        doubles: 0,
    };
    o.text
        .push_str("static const rl_spu_fx_vec fx_vecs[] = {\n");
    for op in 0..=fpcore::FI {
        for _ in 0..50 {
            let (a, b, c) = (single(&mut r), single(&mut r), single(&mut r));
            let i8 = (r.next() % 256) as u8;
            o.single(op, a, b, c, i8);
        }
        for &a in &SINGLES {
            o.single(
                op,
                a,
                SINGLES[(r.next() % 24) as usize],
                SINGLES[(r.next() % 24) as usize],
                (r.next() % 256) as u8,
            );
        }
    }
    let probe = fixture("fp_probe.bin.zst");
    let (mut n_est, mut n_fi, mut n_cfl, mut n_d) = (0usize, 0usize, 0usize, 0usize);
    let mut dbl: Vec<(u8, u64, u64, u64, u8)> = Vec::new();
    for rec in &probe {
        let w = &rec.words;
        match rec.tag {
            1 | 2 => {
                n_est += 1;
                if n_est % 24 == 0 {
                    let op = if rec.tag == 1 {
                        fpcore::FREST
                    } else {
                        fpcore::FRSQEST
                    };
                    for &x in &w[..4] {
                        o.single(op, x, 0, 0, 0);
                    }
                }
            }
            3 | 4 => {
                n_fi += 1;
                if n_fi % 12 == 0 {
                    for l in 0..4 {
                        o.single(fpcore::FI, w[l], w[4 + l], 0, 0);
                    }
                }
            }
            10 => {
                n_cfl += 1;
                let i8 = (173 - u32::from(rec.extra)) as u8;
                if n_cfl % 2 == 0 {
                    for &x in &w[..4] {
                        o.single(fpcore::CFLTS, x, 0, 0, i8);
                        o.single(fpcore::CFLTU, x, 0, 0, i8);
                    }
                }
            }
            5..=7 => {
                n_d += 1;
                if n_d % 8 == 0 {
                    let op = match rec.tag {
                        5 => fpcore::DFA,
                        6 => fpcore::DFM,
                        _ => fpcore::DFMA,
                    };
                    for j in 0..2 {
                        dbl.push((
                            op,
                            dword(w, j),
                            dword(&w[4..], j),
                            dword(&w[8..], j),
                            rec.extra,
                        ));
                    }
                }
            }
            8 => {
                for j in 0..2 {
                    dbl.push((fpcore::FRDS, dword(w, j), 0, 0, rec.extra));
                }
            }
            9 => {
                for j in 0..2 {
                    dbl.push((fpcore::FESD, u64::from(w[2 * j]) << 32, 0, 0, 0));
                }
            }
            t => panic!("unknown record tag {t}"),
        }
    }
    o.text
        .push_str("};\n\nstatic const rl_spu_fd_vec fd_vecs[] = {\n");
    for op in 0..=fpcore::FESD {
        for _ in 0..50 {
            let (a, b, c) = (double(&mut r), double(&mut r), double(&mut r));
            o.double(op, a, b, c, (r.next() % 4) as u8);
        }
        for &a in &DOUBLES {
            o.double(
                op,
                a,
                DOUBLES[(r.next() % 24) as usize],
                DOUBLES[(r.next() % 24) as usize],
                (r.next() % 4) as u8,
            );
        }
    }
    for (op, a, b, c, rn) in dbl {
        o.double(op, a, b, c, rn);
    }
    o.text.push_str("};\n");
    format!(
        "typedef struct rl_spu_fx_vec {{ uint8_t op; uint32_t a, b, c; uint8_t i8; uint32_t flags, result; }} rl_spu_fx_vec;\ntypedef struct rl_spu_fd_vec {{ uint8_t op; uint64_t a, b, c; uint8_t rn; uint32_t flags; uint64_t result; }} rl_spu_fd_vec;\n\n{}",
        o.text
    )
}

#[test]
fn the_c_vectors_are_current() {
    let path = format!(
        "{}/../../runtime/cpus/spu/tests/fpvec.h",
        env!("CARGO_MANIFEST_DIR")
    );
    let want = vectors();
    if std::env::var_os("RELIFT_BLESS").is_some() {
        relift_cache::write_if_changed(std::path::Path::new(&path), want.as_bytes()).unwrap();
        return;
    }
    let have = std::fs::read_to_string(&path).expect("runtime/cpus/spu/tests/fpvec.h");
    assert!(have == want, "fpvec.h is stale: RELIFT_BLESS=1 rewrites it");
}
