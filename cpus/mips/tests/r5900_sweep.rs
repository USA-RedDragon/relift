//! Every R5900 template against a recorded sweep: each encoding with a
//! template runs on pseudo-random words of its encoding and pseudo-random
//! machine states (float lanes drawn from zeros, denormals, the largest
//! exponents, ±Fmax and random bits) through the IR interpreter, and the
//! states it leaves are folded into one digest per template class.
//! `data/r5900_sweep.txt` holds the digests the templates gave when the
//! file was written, so a change of the generator that must not change
//! what an instruction does (sharing code between templates, keeping loops
//! as loops) is checked over every encoding, not only the ones the
//! ps2autotests replays reach.
//!
//! `RELIFT_SWEEP_PRINT=1` prints the digests for the file (run with
//! `--nocapture`).

use relift_cpu_mips::r5900::decode;
use relift_cpu_mips::r5900::lift::{self, rt::VU0_MEM};
use relift_cpu_mips::r5900::regs;
use relift_ir::interp::{self, Error, FlatMemory, Intrinsics, State};

const PC: u32 = 0x0010_0000;
const WORDS: u32 = 48;
const RECORDED: &str = include_str!("data/r5900_sweep.txt");

/// FNV-1a over 64-bit pieces.
struct Digest(u64);

impl Digest {
    fn add(&mut self, x: u128) {
        for b in x.to_le_bytes() {
            self.0 ^= u64::from(b);
            self.0 = self.0.wrapping_mul(0x0100_0000_01b3);
        }
    }
    fn text(&mut self, s: &str) {
        for b in s.bytes() {
            self.0 ^= u64::from(b);
            self.0 = self.0.wrapping_mul(0x0100_0000_01b3);
        }
    }
}

struct Rng(u64);

impl Rng {
    fn next(&mut self) -> u64 {
        self.0 ^= self.0 << 13;
        self.0 ^= self.0 >> 7;
        self.0 ^= self.0 << 17;
        self.0
    }
    /// A float lane: an edge value or random bits.
    fn lane(&mut self) -> u32 {
        let r = self.next();
        let s = ((r >> 8) as u32 & 1) << 31;
        let m = (r >> 32) as u32 & 0x007F_FFFF;
        match r % 8 {
            0 => s,
            1 => s | m,
            2 => s | 0x7FFF_FFFF,
            3 => s | (0xFE << 23) | m,
            4 => s | (1 << 23) | m,
            5 => s | (((r >> 16) as u32 & 0xFF) << 23),
            _ => (r >> 16) as u32,
        }
    }
    fn quad(&mut self) -> u128 {
        (0..4).fold(0u128, |q, i| q | (u128::from(self.lane()) << (32 * i)))
    }
}

/// The runtime's side: every intrinsic answers a hash of its arguments, and
/// each call goes into the digest.
struct Runtime<'d> {
    d: &'d mut Digest,
}

impl Intrinsics for Runtime<'_> {
    fn call(&mut self, name: &'static str, a: &[u128]) -> Result<u128, Error> {
        self.d.text(name);
        let mut h = Digest(0xcbf2_9ce4_8422_2325);
        for &x in a {
            self.d.add(x);
            h.add(x);
        }
        Ok(u128::from(h.0))
    }
}

/// The digest of every template of `class`, and how many words lifted.
fn sweep(class: &str) -> (u64, usize) {
    let mut d = Digest(0xcbf2_9ce4_8422_2325);
    let mut rng = Rng(0x9E37_79B9_7F4A_7C15);
    let mut lifted = 0;
    let file = regs::regs();
    for &(enc, mask, value, c) in decode::forms() {
        if c != class || !lift::has_template(enc) {
            continue;
        }
        d.text(enc.name());
        for _ in 0..WORDS {
            let word = value | (rng.next() as u32 & !mask);
            let mut st = State::new(file.len());
            for (i, r) in st.regs.iter_mut().enumerate() {
                let w = file.width(relift_ir::Reg(i as u16)).bits();
                let q = rng.quad();
                *r = if w >= 128 { q } else { q & ((1u128 << w) - 1) };
            }
            st.regs[regs::STATUS.index()] |= 0xF << 28;
            let mut mem = FlatMemory {
                base: VU0_MEM as u64,
                bytes: (0..0x1000).map(|_| rng.next() as u8).collect(),
            };
            d.add(u128::from(word));
            let l = match lift::lift(PC, word, 0) {
                Ok(l) => l,
                Err(e) => {
                    d.text(&e.to_string());
                    continue;
                }
            };
            lifted += 1;
            let out = interp::run(&l.block, &mut st, &mut mem, &mut Runtime { d: &mut d });
            match out {
                Ok(o) => d.text(&format!("{:?}", o.flow)),
                Err(e) => d.text(&format!("{e:?}")),
            }
            for &r in &st.regs {
                d.add(r);
            }
            for c in mem.bytes.chunks(16) {
                d.add(c.iter().rev().fold(0u128, |q, &b| (q << 8) | u128::from(b)));
            }
        }
    }
    (d.0, lifted)
}

#[test]
fn every_template_gives_the_recorded_states() {
    let classes = ["int", "mmi", "cop1", "cop2", "ldst", "branch", "system"];
    let got: Vec<String> = classes
        .iter()
        .map(|c| {
            let (h, n) = sweep(c);
            format!("{c} {h:016x} {n}")
        })
        .collect();
    if std::env::var_os("RELIFT_SWEEP_PRINT").is_some() {
        println!("{}", got.join("\n"));
        return;
    }
    let want: Vec<&str> = RECORDED.lines().collect();
    assert_eq!(got, want, "a template's results changed");
}
