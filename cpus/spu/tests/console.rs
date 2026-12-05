//! Every record of the floating-point probe as a PS3 ran it (Rebug 4.81.2
//! REX; the probe is `tests/probe`), replayed through the lifted
//! instructions on the IR interpreter: each result word and FPSCR flag the
//! console gave must come out the same.
//!
//! `tests/console/fp_probe.bin.zst` holds the console's records exactly
//! (22,246 records, 279,496 words), packed by `tests/console/pack.py` from
//! the probe's text output, sha256
//! 33181c92eb32d0d50c3dcd7dafb36fd531b877f126ad08a5931e7be3b7ef7e8f.

use std::collections::BTreeMap;

use relift_cpu_spu::fpcore::{self, FDBL, FEXT};
use relift_cpu_spu::lift::FP_UNKNOWN;
use relift_cpu_spu::{lift_word, regs};
use relift_ir::Flow;
use relift_ir::interp::{self, Error, FlatMemory, Intrinsics, State};

struct Rt;

impl Intrinsics for Rt {
    fn call(&mut self, name: &'static str, a: &[u128]) -> Result<u128, Error> {
        match name {
            FEXT => Ok(fpcore::eval(
                a[0] as u8,
                a[1] as u32,
                a[2] as u32,
                a[3] as u32,
                a[4] as u8,
            )),
            FDBL => Ok(fpcore::eval_double(
                a[0] as u8,
                a[1] as u64,
                a[2] as u64,
                a[3] as u64,
                a[4] as u8,
            )),
            _ => Err(Error::UnknownIntrinsic(name)),
        }
    }
}

struct Spu {
    st: State,
    mem: FlatMemory,
}

impl Spu {
    fn new() -> Spu {
        Spu {
            st: State::new(regs::regs().len()),
            mem: FlatMemory {
                base: 0,
                bytes: vec![0; 16],
            },
        }
    }

    fn r(&self, n: u8) -> u128 {
        self.st.regs[regs::gpr(n).index()]
    }

    fn set(&mut self, n: u8, v: u128) {
        self.st.regs[regs::gpr(n).index()] = v;
    }

    fn fpscr(&self) -> u128 {
        self.st.regs[regs::FPSCR.index()]
    }

    fn run(&mut self, word: u32) {
        let l = lift_word(word, 0x100).unwrap_or_else(|e| panic!("{word:#010x}: {e}"));
        l.block.verify().expect("verifies");
        let o = interp::run(&l.block, &mut self.st, &mut self.mem, &mut Rt).expect("runs");
        assert_ne!(
            o.flow,
            Flow::Trap(FP_UNKNOWN),
            "{word:#010x} left through FP_UNKNOWN"
        );
    }
}

fn rr(op: u32, rb: u8, ra: u8, rt: u8) -> u32 {
    (op << 21) | (u32::from(rb) << 14) | (u32::from(ra) << 7) | u32::from(rt)
}

fn ri8(op: u32, i8: u32, ra: u8, rt: u8) -> u32 {
    (op << 22) | ((i8 & 0xFF) << 14) | (u32::from(ra) << 7) | u32::from(rt)
}

fn q(w: &[u32]) -> u128 {
    w.iter().fold(0, |a, x| (a << 32) | u128::from(*x))
}

struct Record {
    tag: u8,
    extra: u8,
    words: Vec<u32>,
}

fn records() -> Vec<Record> {
    let path = concat!(
        env!("CARGO_MANIFEST_DIR"),
        "/tests/console/fp_probe.bin.zst"
    );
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

/// The FPSCR with RN0 and RN1 both `rn` (page 200).
fn mode(rn: u8) -> u128 {
    let rn = u128::from(rn & 3);
    (rn << 10 | rn << 8) << 96
}

const FREST: u8 = 1;
const FRSQEST: u8 = 2;
const FI_FREST: u8 = 3;
const FI_FRSQEST: u8 = 4;
const DFA: u8 = 5;
const DFM: u8 = 6;
const DFMA: u8 = 7;
const FRDS: u8 = 8;
const FESD: u8 = 9;
const CFL: u8 = 10;

#[test]
fn the_model_reproduces_every_console_record() {
    let recs = records();
    assert_eq!(recs.len(), 22_246, "the fixture's records");
    assert_eq!(
        recs.iter().map(|r| r.words.len()).sum::<usize>(),
        279_496,
        "the fixture's words"
    );
    let mut checked: BTreeMap<u8, usize> = BTreeMap::new();
    let mut bad: BTreeMap<u8, Vec<String>> = BTreeMap::new();
    let mut fail = |tag: u8, msg: String| bad.entry(tag).or_default().push(msg);
    for r in &recs {
        let w = &r.words;
        let mut s = Spu::new();
        match r.tag {
            FREST | FRSQEST => {
                // input, result, FPSCR after the instruction alone.
                s.set(3, q(&w[0..4]));
                s.run(rr(
                    if r.tag == FREST {
                        0b00110111000
                    } else {
                        0b00110111001
                    },
                    0,
                    3,
                    6,
                ));
                if (s.r(6), s.fpscr()) != (q(&w[4..8]), q(&w[8..12])) {
                    fail(
                        r.tag,
                        format!(
                            "in {:08x?} got {:#034x} {:#034x}",
                            &w[0..4],
                            s.r(6),
                            s.fpscr()
                        ),
                    );
                }
            }
            FI_FREST | FI_FRSQEST => {
                // operand, estimate, fi result.
                s.set(3, q(&w[0..4]));
                s.set(4, q(&w[4..8]));
                s.run(rr(0b01111010100, 4, 3, 6));
                if s.r(6) != q(&w[8..12]) {
                    fail(
                        r.tag,
                        format!(
                            "a {:08x?} b {:08x?} got {:#034x}",
                            &w[0..4],
                            &w[4..8],
                            s.r(6)
                        ),
                    );
                }
            }
            DFA | DFM | DFMA => {
                // a, b, c, result, FPSCR; the rounding mode in `extra`.
                let word = match r.tag {
                    DFA => rr(0b01011001100, 4, 3, 6),
                    DFM => rr(0b01011001110, 4, 3, 6),
                    _ => rr(0b01101011100, 4, 3, 6),
                };
                s.st.regs[regs::FPSCR.index()] = mode(r.extra);
                s.set(3, q(&w[0..4]));
                s.set(4, q(&w[4..8]));
                s.set(6, q(&w[8..12]));
                s.run(word);
                if (s.r(6), s.fpscr()) != (q(&w[12..16]), q(&w[16..20])) {
                    fail(
                        r.tag,
                        format!(
                            "rn {} a {:08x?} b {:08x?} c {:08x?} got {:#034x} {:#034x}",
                            r.extra,
                            &w[0..4],
                            &w[4..8],
                            &w[8..12],
                            s.r(6),
                            s.fpscr()
                        ),
                    );
                }
            }
            FRDS => {
                s.st.regs[regs::FPSCR.index()] = mode(r.extra);
                s.set(3, q(&w[0..4]));
                s.run(rr(0b01110111001, 0, 3, 6));
                if (s.r(6), s.fpscr()) != (q(&w[12..16]), q(&w[16..20])) {
                    fail(
                        r.tag,
                        format!(
                            "rn {} a {:08x?} got {:#034x} {:#034x}",
                            r.extra,
                            &w[0..4],
                            s.r(6),
                            s.fpscr()
                        ),
                    );
                }
            }
            FESD => {
                s.set(3, q(&w[0..4]));
                s.run(rr(0b01110111000, 0, 3, 6));
                if (s.r(6), s.fpscr()) != (q(&w[4..8]), q(&w[8..12])) {
                    fail(
                        r.tag,
                        format!(
                            "a {:08x?} got {:#034x} {:#034x}",
                            &w[0..4],
                            s.r(6),
                            s.fpscr()
                        ),
                    );
                }
            }
            CFL => {
                // input, cflts result, cfltu result; `extra` is the scale,
                // the assembler's operand: I8 = 173 - scale (page 221).
                let i8 = 173 - u32::from(r.extra);
                s.set(3, q(&w[0..4]));
                s.run(ri8(0b0111011000, i8, 3, 6));
                s.run(ri8(0b0111011001, i8, 3, 7));
                if (s.r(6), s.r(7)) != (q(&w[4..8]), q(&w[8..12])) {
                    fail(
                        r.tag,
                        format!(
                            "i8 {i8} in {:08x?} got {:#034x} {:#034x}",
                            &w[0..4],
                            s.r(6),
                            s.r(7)
                        ),
                    );
                }
            }
            t => panic!("unknown record tag {t}"),
        }
        *checked.entry(r.tag).or_default() += 1;
    }
    let want: BTreeMap<u8, usize> = [
        (FREST, 8196),
        (FRSQEST, 8196),
        (FI_FREST, 2048),
        (FI_FRSQEST, 2048),
        (DFA, 512),
        (DFM, 512),
        (DFMA, 512),
        (FRDS, 32),
        (FESD, 6),
        (CFL, 184),
    ]
    .into_iter()
    .collect();
    let mut report = String::new();
    for (tag, v) in &bad {
        report += &format!("tag {tag}: {} records differ, first: {}\n", v.len(), v[0]);
    }
    assert!(report.is_empty(), "{report}");
    assert_eq!(checked, want, "records checked per kind");
}
