//! The lifted SPU instructions on the IR interpreter against known
//! answers: the cases the SPU ISA 1.2 states outright (the generate-controls
//! masks, `shufb`'s constant selectors, the form-select-mask examples), and
//! every encoding against a reference written here from the ISA's register
//! transfer language, independently of the Sail model, over random and
//! edge-case operands.

use relift_cpu_spu::lift::{
    EXT_COND, HALT, LiftError, RCHCNT, RDCH, SET_INTERRUPTS, STOP, STOPD, WRCH,
};
use relift_cpu_spu::{Encoding, decode, lift_word, regs};
use relift_ir::Flow;
use relift_ir::interp::{self, Error, FlatMemory, Intrinsics, State};

struct NoIntrinsics;

impl Intrinsics for NoIntrinsics {
    fn call(&mut self, name: &'static str, _a: &[u128]) -> Result<u128, Error> {
        Err(Error::UnknownIntrinsic(name))
    }
}

/// The channel interface as a test sees it: every call recorded.
#[derive(Default)]
struct Channels {
    calls: Vec<(&'static str, Vec<u128>)>,
    event: bool,
}

impl Intrinsics for Channels {
    fn call(&mut self, name: &'static str, a: &[u128]) -> Result<u128, Error> {
        self.calls.push((name, a.to_vec()));
        Ok(match name {
            RDCH => 0xAAAA_0000_0000_0000_0000_0000_0000_0000 | a[0],
            RCHCNT => 0x40 + a[0],
            EXT_COND => u128::from(self.event),
            WRCH | SET_INTERRUPTS => 0,
            _ => return Err(Error::UnknownIntrinsic(name)),
        })
    }
}

const LS: usize = 0x4_0000;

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
                bytes: vec![0; LS],
            },
        }
    }

    fn r(&self, n: u8) -> u128 {
        self.st.regs[regs::gpr(n).index()]
    }

    fn set(&mut self, n: u8, v: u128) {
        self.st.regs[regs::gpr(n).index()] = v;
    }

    fn ls(&self, a: usize) -> u128 {
        u128::from_be_bytes(self.mem.bytes[a..a + 16].try_into().unwrap())
    }

    fn set_ls(&mut self, a: usize, v: u128) {
        self.mem.bytes[a..a + 16].copy_from_slice(&v.to_be_bytes());
    }

    /// Runs `word` at `pc`; gives the next PC.
    fn run(&mut self, word: u32, pc: u32) -> u64 {
        self.exit(word, pc, &mut NoIntrinsics).0
    }

    /// Runs `word` at `pc` with `rt`; gives the next PC and the exit kind.
    fn exit(&mut self, word: u32, pc: u32, rt: &mut dyn Intrinsics) -> (u64, Flow) {
        let l = lift_word(word, pc).unwrap_or_else(|e| panic!("{word:#010x}: {e}"));
        l.block.verify().expect("verifies");
        let o = interp::run(&l.block, &mut self.st, &mut self.mem, rt).expect("runs");
        (o.next, o.flow)
    }
}

// Encoders (ISA 2.3: bit 0 is the most significant).

fn rr(op: u32, rb: u8, ra: u8, rt: u8) -> u32 {
    (op << 21) | (u32::from(rb) << 14) | (u32::from(ra) << 7) | u32::from(rt)
}

fn rrr(op: u32, rt: u8, rb: u8, ra: u8, rc: u8) -> u32 {
    (op << 28)
        | (u32::from(rt) << 21)
        | (u32::from(rb) << 14)
        | (u32::from(ra) << 7)
        | u32::from(rc)
}

fn ri7(op: u32, i7: u32, ra: u8, rt: u8) -> u32 {
    (op << 21) | ((i7 & 0x7F) << 14) | (u32::from(ra) << 7) | u32::from(rt)
}

fn ri10(op: u32, i10: u32, ra: u8, rt: u8) -> u32 {
    (op << 24) | ((i10 & 0x3FF) << 14) | (u32::from(ra) << 7) | u32::from(rt)
}

fn ri16(op: u32, i16: u32, rt: u8) -> u32 {
    (op << 23) | ((i16 & 0xFFFF) << 7) | u32::from(rt)
}

fn ri18(op: u32, i18: u32, rt: u8) -> u32 {
    (op << 25) | ((i18 & 0x3_FFFF) << 7) | u32::from(rt)
}

// Element access, element 0 the most significant (ISA 2.2).

fn b(v: u128, i: usize) -> u8 {
    (v >> (120 - 8 * i)) as u8
}

fn h(v: u128, i: usize) -> u16 {
    (v >> (112 - 16 * i)) as u16
}

fn w(v: u128, i: usize) -> u32 {
    (v >> (96 - 32 * i)) as u32
}

fn d(v: u128, i: usize) -> u64 {
    (v >> (64 - 64 * i)) as u64
}

fn from_b(f: impl Fn(usize) -> u8) -> u128 {
    (0..16).fold(0, |a, i| (a << 8) | u128::from(f(i)))
}

fn from_h(f: impl Fn(usize) -> u16) -> u128 {
    (0..8).fold(0, |a, i| (a << 16) | u128::from(f(i)))
}

fn from_w(f: impl Fn(usize) -> u32) -> u128 {
    (0..4).fold(0, |a, i| (a << 32) | u128::from(f(i)))
}

fn from_d(f: impl Fn(usize) -> u64) -> u128 {
    (0..2).fold(0, |a, i| (a << 64) | u128::from(f(i)))
}

fn sext(x: u32, bits: u32) -> u32 {
    (((x << (32 - bits)) as i32) >> (32 - bits)) as u32
}

/// Runs a register-to-register instruction with RA = `a`, RB = `bb`,
/// RC = `c` and RT's old value `t` (registers 3, 4, 5 and 6).
fn exec(word_of: impl Fn(u8, u8, u8, u8) -> u32, a: u128, bb: u128, c: u128, t: u128) -> u128 {
    let mut s = Spu::new();
    s.set(3, a);
    s.set(4, bb);
    s.set(5, c);
    s.set(6, t);
    s.run(word_of(6, 3, 4, 5), 0x100);
    s.r(6)
}

/// A deterministic generator (xorshift) for operands, mixed with edge
/// values.
struct Rng(u64);

impl Rng {
    fn next(&mut self) -> u64 {
        self.0 ^= self.0 << 13;
        self.0 ^= self.0 >> 7;
        self.0 ^= self.0 << 17;
        self.0
    }

    fn q(&mut self) -> u128 {
        let edges = [
            0u128,
            u128::MAX,
            0x8000_0000_8000_0000_8000_0000_8000_0000,
            0x7FFF_FFFF_7FFF_FFFF_7FFF_FFFF_7FFF_FFFF,
            0x0001_0002_0003_0004_FFFF_8000_7FFF_0001,
            0x0000_0001_0000_001F_0000_0020_0000_003F,
        ];
        match self.next() % 8 {
            k @ 0..=5 => edges[k as usize],
            _ => (u128::from(self.next()) << 64) | u128::from(self.next()),
        }
    }
}

// The ISA's stated cases.

#[test]
fn generate_controls_insert_at_the_address() {
    // ISA 3 (cbd to cdx) and Appendix B: 0x101112...1F with the element's
    // bytes (0x03; 0x0203; 0x00010203; 0x0001020304050607) at the address.
    let base = 0x1011_1213_1415_1617_1819_1A1B_1C1D_1E1Fu128;
    let cases: &[(u32, u32, u128)] = &[
        (0b00111110100, 5, 0x1011_1213_1403_1617_1819_1A1B_1C1D_1E1F),
        (0b00111110101, 5, 0x1011_1213_0203_1617_1819_1A1B_1C1D_1E1F),
        (0b00111110110, 5, 0x1011_1213_0001_0203_1819_1A1B_1C1D_1E1F),
        (0b00111110110, 13, 0x1011_1213_1415_1617_1819_1A1B_0001_0203),
        (0b00111110111, 13, 0x1011_1213_1415_1617_0001_0203_0405_0607),
    ];
    for &(op, i7, want) in cases {
        let mut s = Spu::new();
        s.set(3, 0x20 << 96); // RA's preferred slot: an aligned address
        s.run(ri7(op, i7, 3, 6), 0);
        assert_eq!(s.r(6), want, "op {op:#b} offset {i7}");
        assert_ne!(want, base);
    }
    // x-form: the sum of RA and RB.
    let mut s = Spu::new();
    s.set(3, 0x1000_0000u128 << 96);
    s.set(4, 7u128 << 96);
    s.run(rr(0b00111010100, 4, 3, 6), 0);
    assert_eq!(s.r(6), 0x1011_1213_1415_1603_1819_1A1B_1C1D_1E1F);
}

#[test]
fn shufb_constant_selectors() {
    // ISA page 116: 0b10xxxxxx gives 0x00, 0b110xxxxx 0xFF, 0b111xxxxx 0x80;
    // otherwise byte (b & 0x1F) of RA || RB.
    let a = 0x0001_0203_0405_0607_0809_0A0B_0C0D_0E0Fu128;
    let bb = 0x1011_1213_1415_1617_1819_1A1B_1C1D_1E1Fu128;
    let c = 0x80C0_E01F_003F_9FDF_FF10_2030_4050_6070u128;
    let want = 0x00FF_801F_001F_00FF_8010_0010_0010_0010u128;
    assert_eq!(
        exec(|t, a, b, c| rrr(0b1011, t, b, a, c), a, bb, c, 0),
        want
    );
}

#[test]
fn constant_formation() {
    let mut s = Spu::new();
    s.run(ri16(0b010000001, 0x8001, 7), 0); // il r7, -32767
    assert_eq!(s.r(7), 0xFFFF_8001_FFFF_8001_FFFF_8001_FFFF_8001);
    s.run(ri16(0b010000011, 0xC0E0, 7), 0); // ilh
    assert_eq!(s.r(7), 0xC0E0_C0E0_C0E0_C0E0_C0E0_C0E0_C0E0_C0E0);
    s.run(ri16(0b010000010, 0x1234, 7), 0); // ilhu
    assert_eq!(s.r(7), 0x1234_0000_1234_0000_1234_0000_1234_0000);
    s.run(ri16(0b011000001, 0x5678, 7), 0); // iohl
    assert_eq!(s.r(7), 0x1234_5678_1234_5678_1234_5678_1234_5678);
    s.run(ri18(0b0100001, 0x3_FFFF, 7), 0); // ila: 18 bits, zero-extended
    assert_eq!(s.r(7), 0x0003_FFFF_0003_FFFF_0003_FFFF_0003_FFFF);
    s.run(ri16(0b001100101, 0xA50F, 7), 0); // fsmbi
    assert_eq!(s.r(7), 0xFF00_FF00_00FF_00FF_0000_0000_FFFF_FFFF);
}

#[test]
fn loads_and_stores_mask_the_address() {
    let mut s = Spu::new();
    let v = 0x0011_2233_4455_6677_8899_AABB_CCDD_EEFFu128;
    s.set(9, v);
    // stqd r9, 0x30(r3) with r3 = 0x4_0007: wraps to 0x30 and aligns down.
    s.set(3, 0x4_0007u128 << 96);
    s.run(ri10(0b00100100, 3, 3, 9), 0x200);
    assert_eq!(s.ls(0x30), v);
    // lqd r10, -0x10(r3) with r3 = 0x45: 0x35 aligns to 0x30.
    s.set(3, 0x45u128 << 96);
    s.run(ri10(0b00110100, 0x3FF, 3, 10), 0x200);
    assert_eq!(s.r(10), v);
    // lqx, stqx
    s.set(4, 0x3_FFF0u128 << 96);
    s.set(5, 0x40u128 << 96);
    s.run(rr(0b00101000100, 5, 4, 9), 0); // stqx r9 at 0x3FFF0 + 0x40
    assert_eq!(s.ls(0x30), v);
    s.set_ls(0x3_FFF0, !v);
    s.set(5, 0);
    s.run(rr(0b00111000100, 5, 4, 11), 0);
    assert_eq!(s.r(11), !v);
    // lqa, stqa: I16 || 0b00, sign-extended
    s.run(ri16(0b001100001, 0xFFFC, 12), 0); // -16 -> 0x3FFF0
    assert_eq!(s.r(12), !v);
    s.run(ri16(0b001000001, 0x0040, 12), 0); // 0x100
    assert_eq!(s.ls(0x100), !v);
    // lqr, stqr: relative to the instruction's address
    s.run(ri16(0b001100111, 0x0001, 13), 0x0FC); // 0xFC + 4 = 0x100
    assert_eq!(s.r(13), !v);
    s.run(ri16(0b001000111, 0xFFFF, 9), 0x10C); // 0x10C - 4 = 0x108 -> 0x100
    assert_eq!(s.ls(0x100), v);
}

#[test]
fn next_pc_is_the_following_word() {
    let mut s = Spu::new();
    assert_eq!(s.run(rr(0b00011000000, 4, 3, 6), 0x3_FFFC), 0);
    assert_eq!(s.run(rr(0b00011000000, 4, 3, 6), 0x100), 0x104);
}

// The reference, from the ISA's RTL.

fn shl_w(x: u32, s: u32) -> u32 {
    if s >= 32 { 0 } else { x << s }
}

fn shr_w(x: u32, s: u32) -> u32 {
    if s >= 32 { 0 } else { x >> s }
}

fn sar_w(x: u32, s: u32) -> u32 {
    ((x as i32) >> s.min(31)) as u32
}

fn shl_h(x: u16, s: u32) -> u16 {
    if s >= 16 { 0 } else { x << s }
}

fn shr_h(x: u16, s: u32) -> u16 {
    if s >= 16 { 0 } else { x >> s }
}

fn sar_h(x: u16, s: u32) -> u16 {
    ((x as i16) >> s.min(15)) as u16
}

fn mask_from(bits: u32, n: usize) -> impl Fn(usize) -> bool {
    move |i| (bits >> (n - 1 - i)) & 1 == 1
}

fn gen_ctl(t: u32, n: usize) -> u128 {
    let t = (t & (16 - n as u32)) as usize;
    from_b(|j| {
        if j >= t && j < t + n {
            if n == 8 {
                (j - t) as u8
            } else {
                (4 - n + j - t) as u8
            }
        } else {
            0x10 + j as u8
        }
    })
}

fn rot_q_bytes(x: u128, s: u32) -> u128 {
    x.rotate_left(8 * (s % 16))
}

fn shl_q_bytes(x: u128, s: u32) -> u128 {
    if s >= 16 { 0 } else { x << (8 * s) }
}

fn shr_q_bytes(x: u128, s: u32) -> u128 {
    if s >= 16 { 0 } else { x >> (8 * s) }
}

/// The reference result of `enc` given the operands and, for immediate
/// forms, the immediate the test encodes. RA = a, RB = b, RC = c, RT = t.
fn reference(enc: Encoding, imm: u32, a: u128, bb: u128, c: u128, t: u128) -> Option<u128> {
    use Encoding as E;
    let i10 = sext(imm, 10);
    let i7 = sext(imm, 7);
    let hw = |f: fn(u16, u16) -> u16, y: Option<u16>| from_h(|i| f(h(a, i), y.unwrap_or(h(bb, i))));
    let ww = |f: fn(u32, u32) -> u32, y: Option<u32>| from_w(|i| f(w(a, i), y.unwrap_or(w(bb, i))));
    let bw = |f: fn(u8, u8) -> u8, y: Option<u8>| from_b(|i| f(b(a, i), y.unwrap_or(b(bb, i))));
    let pa = w(a, 0);
    let pb = w(bb, 0);
    Some(match enc {
        E::Cbd => gen_ctl(pa.wrapping_add(i7), 1),
        E::Chd => gen_ctl(pa.wrapping_add(i7), 2),
        E::Cwd => gen_ctl(pa.wrapping_add(i7), 4),
        E::Cdd => gen_ctl(pa.wrapping_add(i7), 8),
        E::Cbx => gen_ctl(pa.wrapping_add(pb), 1),
        E::Chx => gen_ctl(pa.wrapping_add(pb), 2),
        E::Cwx => gen_ctl(pa.wrapping_add(pb), 4),
        E::Cdx => gen_ctl(pa.wrapping_add(pb), 8),
        E::Ah => hw(u16::wrapping_add, None),
        E::A => ww(u32::wrapping_add, None),
        E::Sfh => hw(|x, y| y.wrapping_sub(x), None),
        E::Sf => ww(|x, y| y.wrapping_sub(x), None),
        E::Addx => from_w(|i| w(a, i).wrapping_add(w(bb, i)).wrapping_add(w(t, i) & 1)),
        E::Cg => ww(|x, y| x.overflowing_add(y).1 as u32, None),
        E::Cgx => from_w(|i| {
            let s = u64::from(w(a, i)) + u64::from(w(bb, i)) + u64::from(w(t, i) & 1);
            (s >> 32) as u32
        }),
        E::Sfx => from_w(|i| w(bb, i).wrapping_add(!w(a, i)).wrapping_add(w(t, i) & 1)),
        E::Bg => ww(|x, y| (y >= x) as u32, None),
        E::Bgx => from_w(|i| {
            let (x, y) = (w(a, i), w(bb, i));
            if w(t, i) & 1 == 1 {
                (y >= x) as u32
            } else {
                (y > x) as u32
            }
        }),
        E::Mpy => ww(
            |x, y| (i32::from(x as i16) * i32::from(y as i16)) as u32,
            None,
        ),
        E::Mpyu => ww(|x, y| u32::from(x as u16) * u32::from(y as u16), None),
        E::Mpyh => ww(
            |x, y| (u32::from((x >> 16) as u16) * u32::from(y as u16)) << 16,
            None,
        ),
        E::Mpys => ww(
            |x, y| ((i32::from(x as i16) * i32::from(y as i16)) >> 16) as u32,
            None,
        ),
        E::Mpyhh => ww(
            |x, y| (i32::from((x >> 16) as i16) * i32::from((y >> 16) as i16)) as u32,
            None,
        ),
        E::Mpyhha => from_w(|i| {
            let p = i32::from((w(a, i) >> 16) as i16) * i32::from((w(bb, i) >> 16) as i16);
            (p as u32).wrapping_add(w(t, i))
        }),
        E::Mpyhhu => ww(|x, y| (x >> 16) * (y >> 16), None),
        E::Mpyhhau => from_w(|i| ((w(a, i) >> 16) * (w(bb, i) >> 16)).wrapping_add(w(t, i))),
        E::Mpya => from_w(|i| {
            let p = i32::from(w(a, i) as i16) * i32::from(w(bb, i) as i16);
            (p as u32).wrapping_add(w(c, i))
        }),
        E::Avgb => bw(|x, y| ((u16::from(x) + u16::from(y) + 1) >> 1) as u8, None),
        E::Absdb => bw(|x, y| x.abs_diff(y), None),
        E::And => a & bb,
        E::Andc => a & !bb,
        E::Or => a | bb,
        E::Orc => a | !bb,
        E::Xor => a ^ bb,
        E::Nand => !(a & bb),
        E::Nor => !(a | bb),
        E::Eqv => a ^ !bb,
        E::Shlh => from_h(|i| shl_h(h(a, i), u32::from(h(bb, i) & 0x1F))),
        E::Shl => from_w(|i| shl_w(w(a, i), w(bb, i) & 0x3F)),
        E::Roth => from_h(|i| h(a, i).rotate_left(u32::from(h(bb, i) & 0xF))),
        E::Rot => from_w(|i| w(a, i).rotate_left(w(bb, i) & 0x1F)),
        E::Rothm => from_h(|i| shr_h(h(a, i), u32::from(0u16.wrapping_sub(h(bb, i)) & 0x1F))),
        E::Rotm => from_w(|i| shr_w(w(a, i), 0u32.wrapping_sub(w(bb, i)) & 0x3F)),
        E::Rotmah => from_h(|i| sar_h(h(a, i), u32::from(0u16.wrapping_sub(h(bb, i)) & 0x1F))),
        E::Rotma => from_w(|i| sar_w(w(a, i), 0u32.wrapping_sub(w(bb, i)) & 0x3F)),
        E::Ahi => hw(u16::wrapping_add, Some(i10 as u16)),
        E::Ai => ww(u32::wrapping_add, Some(i10)),
        E::Sfhi => hw(|x, y| y.wrapping_sub(x), Some(i10 as u16)),
        E::Sfi => ww(|x, y| y.wrapping_sub(x), Some(i10)),
        E::Mpyi => ww(
            |x, y| (i32::from(x as i16) * i32::from(y as i16)) as u32,
            Some(i10),
        ),
        E::Mpyui => ww(|x, y| u32::from(x as u16) * u32::from(y as u16), Some(i10)),
        E::Andbi => bw(|x, y| x & y, Some(i10 as u8)),
        E::Andhi => hw(|x, y| x & y, Some(i10 as u16)),
        E::Andi => ww(|x, y| x & y, Some(i10)),
        E::Orbi => bw(|x, y| x | y, Some(i10 as u8)),
        E::Orhi => hw(|x, y| x | y, Some(i10 as u16)),
        E::Ori => ww(|x, y| x | y, Some(i10)),
        E::Xorbi => bw(|x, y| x ^ y, Some(i10 as u8)),
        E::Xorhi => hw(|x, y| x ^ y, Some(i10 as u16)),
        E::Xori => ww(|x, y| x ^ y, Some(i10)),
        E::Shlhi => from_h(|i| shl_h(h(a, i), i7 & 0x1F)),
        E::Shli => from_w(|i| shl_w(w(a, i), i7 & 0x3F)),
        E::Rothi => from_h(|i| h(a, i).rotate_left(i7 & 0xF)),
        E::Roti => from_w(|i| w(a, i).rotate_left(i7 & 0x1F)),
        E::Rothmi => from_h(|i| shr_h(h(a, i), 0u32.wrapping_sub(i7) & 0x1F)),
        E::Rotmi => from_w(|i| shr_w(w(a, i), 0u32.wrapping_sub(i7) & 0x3F)),
        E::Rotmahi => from_h(|i| sar_h(h(a, i), 0u32.wrapping_sub(i7) & 0x1F)),
        E::Rotmai => from_w(|i| sar_w(w(a, i), 0u32.wrapping_sub(i7) & 0x3F)),
        E::Clz => from_w(|i| w(a, i).leading_zeros()),
        E::Cntb => from_b(|i| b(a, i).count_ones() as u8),
        E::Xsbh => from_h(|i| h(a, i) as u8 as i8 as i16 as u16),
        E::Xshw => from_w(|i| w(a, i) as u16 as i16 as i32 as u32),
        E::Xswd => from_d(|i| d(a, i) as u32 as i32 as i64 as u64),
        E::Fsmb => {
            let m = mask_from(pa & 0xFFFF, 16);
            from_b(|i| if m(i) { 0xFF } else { 0 })
        }
        E::Fsmh => {
            let m = mask_from(pa & 0xFF, 8);
            from_h(|i| if m(i) { 0xFFFF } else { 0 })
        }
        E::Fsm => {
            let m = mask_from(pa & 0xF, 4);
            from_w(|i| if m(i) { u32::MAX } else { 0 })
        }
        E::Gbb => u128::from((0..16).fold(0u32, |s, i| (s << 1) | u32::from(b(a, i) & 1))) << 96,
        E::Gbh => u128::from((0..8).fold(0u32, |s, i| (s << 1) | u32::from(h(a, i) & 1))) << 96,
        E::Gb => u128::from((0..4).fold(0u32, |s, i| (s << 1) | (w(a, i) & 1))) << 96,
        E::Sumb => from_h(|i| {
            let k = i / 2;
            let src = if i % 2 == 0 { bb } else { a };
            (0..4).map(|j| u16::from(b(src, 4 * k + j))).sum()
        }),
        E::Orx => u128::from(w(a, 0) | w(a, 1) | w(a, 2) | w(a, 3)) << 96,
        E::Selb => (c & bb) | (!c & a),
        E::Shufb => from_b(|j| {
            let s = b(c, j);
            if s & 0xC0 == 0x80 {
                0
            } else if s & 0xE0 == 0xC0 {
                0xFF
            } else if s & 0xE0 == 0xE0 {
                0x80
            } else {
                let k = usize::from(s & 0x1F);
                if k < 16 { b(a, k) } else { b(bb, k - 16) }
            }
        }),
        E::Shlqbi => a << (pb & 7),
        E::Shlqby => shl_q_bytes(a, pb & 0x1F),
        E::Shlqbybi => shl_q_bytes(a, (pb >> 3) & 0x1F),
        E::Rotqbi => a.rotate_left(pb & 7),
        E::Rotqby => rot_q_bytes(a, pb & 0xF),
        E::Rotqbybi => rot_q_bytes(a, (pb >> 3) & 0xF),
        E::Rotqmbi => a >> (0u32.wrapping_sub(pb) & 7),
        E::Rotqmby => shr_q_bytes(a, 0u32.wrapping_sub(pb) & 0x1F),
        E::Rotqmbybi => shr_q_bytes(a, 0u32.wrapping_sub((pb >> 3) & 0x1F) & 0x1F),
        E::Shlqbii => a << (i7 & 7),
        E::Shlqbyi => shl_q_bytes(a, i7 & 0x1F),
        E::Rotqbii => a.rotate_left(i7 & 7),
        E::Rotqbyi => rot_q_bytes(a, i7 & 0xF),
        E::Rotqmbii => a >> (0u32.wrapping_sub(i7) & 7),
        E::Rotqmbyi => shr_q_bytes(a, 0u32.wrapping_sub(i7) & 0x1F),
        E::Ceqb => bw(|x, y| if x == y { 0xFF } else { 0 }, None),
        E::Ceqh => hw(|x, y| if x == y { 0xFFFF } else { 0 }, None),
        E::Ceq => ww(|x, y| if x == y { u32::MAX } else { 0 }, None),
        E::Cgtb => bw(|x, y| if x as i8 > y as i8 { 0xFF } else { 0 }, None),
        E::Cgth => hw(|x, y| if x as i16 > y as i16 { 0xFFFF } else { 0 }, None),
        E::Cgt => ww(|x, y| if x as i32 > y as i32 { u32::MAX } else { 0 }, None),
        E::Clgtb => bw(|x, y| if x > y { 0xFF } else { 0 }, None),
        E::Clgth => hw(|x, y| if x > y { 0xFFFF } else { 0 }, None),
        E::Clgt => ww(|x, y| if x > y { u32::MAX } else { 0 }, None),
        // The byte immediates take I10's low 8 bits (ISA page 157).
        E::Ceqbi => bw(|x, y| if x == y { 0xFF } else { 0 }, Some(i10 as u8)),
        E::Ceqhi => hw(|x, y| if x == y { 0xFFFF } else { 0 }, Some(i10 as u16)),
        E::Ceqi => ww(|x, y| if x == y { u32::MAX } else { 0 }, Some(i10)),
        E::Cgtbi => bw(
            |x, y| if x as i8 > y as i8 { 0xFF } else { 0 },
            Some(i10 as u8),
        ),
        E::Cgthi => hw(
            |x, y| if x as i16 > y as i16 { 0xFFFF } else { 0 },
            Some(i10 as u16),
        ),
        E::Cgti => ww(
            |x, y| if x as i32 > y as i32 { u32::MAX } else { 0 },
            Some(i10),
        ),
        E::Clgtbi => bw(|x, y| if x > y { 0xFF } else { 0 }, Some(i10 as u8)),
        E::Clgthi => hw(|x, y| if x > y { 0xFFFF } else { 0 }, Some(i10 as u16)),
        E::Clgti => ww(|x, y| if x > y { u32::MAX } else { 0 }, Some(i10)),
        _ => return None,
    })
}

/// The word of `enc` with RT 6, RA 3, RB 4, RC 5 and immediate `imm`,
/// built from the encoding's fixed bits: the operand fields are the ones
/// its format leaves free.
fn word(enc: Encoding, imm: u32) -> u32 {
    let (_, mask, value) = relift_cpu_spu::decode::forms()
        .find(|f| f.0 == enc)
        .expect("in the table");
    let fields = match mask.leading_ones() {
        4 => (6 << 21) | (4 << 14) | (3 << 7) | 5,
        8 => ((imm & 0x3FF) << 14) | (3 << 7) | 6,
        _ if is_ri7(enc) => ((imm & 0x7F) << 14) | (3 << 7) | 6,
        _ => (4 << 14) | (3 << 7) | 6,
    };
    let word = value | (fields & !mask);
    assert_eq!(decode(word), Ok(enc), "{word:#010x}");
    word
}

fn is_ri7(enc: Encoding) -> bool {
    use Encoding as E;
    matches!(
        enc,
        E::Cbd
            | E::Chd
            | E::Cwd
            | E::Cdd
            | E::Shlhi
            | E::Shli
            | E::Rothi
            | E::Roti
            | E::Rothmi
            | E::Rotmi
            | E::Rotmahi
            | E::Rotmai
            | E::Shlqbii
            | E::Shlqbyi
            | E::Rotqbii
            | E::Rotqbyi
            | E::Rotqmbii
            | E::Rotqmbyi
    )
}

#[test]
fn every_register_instruction_matches_the_isa() {
    let mut rng = Rng(0x9E37_79B9_7F4A_7C15);
    let mut checked = 0;
    let mut skipped = Vec::new();
    let encs: Vec<Encoding> = relift_cpu_spu::decode::forms().map(|f| f.0).collect();
    for enc in encs {
        let class = relift_cpu_spu::decode::class(enc);
        if reference(enc, 0, 0, 0, 0, 0).is_none() {
            skipped.push((enc, class));
            continue;
        }
        for k in 0..400u32 {
            let imm = match k % 4 {
                0 => rng.next() as u32,
                1 => 0,
                2 => u32::MAX,
                _ => k,
            };
            let (a, bb, c, t) = (rng.q(), rng.q(), rng.q(), rng.q());
            let want = reference(enc, imm, a, bb, c, t).unwrap();
            let got = exec(|_, _, _, _| word(enc, imm), a, bb, c, t);
            assert_eq!(
                got, want,
                "{enc:?} imm {imm:#x}\n a {a:#034x}\n b {bb:#034x}\n c {c:#034x}\n t {t:#034x}"
            );
        }
        checked += 1;
    }
    // The memory, constant, branch, halt, hint, control and channel forms
    // have their own tests here, the floating-point ones in `tests/fp.rs`.
    for (enc, class) in &skipped {
        assert!(
            matches!(
                *class,
                "ldst" | "const" | "branch" | "halt" | "hint" | "control" | "channel" | "fp"
            ),
            "{enc:?} ({class}) has no reference"
        );
    }
    assert_eq!(checked + skipped.len(), 199);
    assert_eq!(checked, 116);
}
// Branches, halts, stops and channels (ISA chapters 7, 8, 10 and 11).

fn pref(x: u32) -> u128 {
    u128::from(x) << 96
}

#[test]
fn relative_and_absolute_branches() {
    let mut s = Spu::new();
    // br +8 words from 0x100; br -1 word from 0 wraps to the top of LS.
    assert_eq!(
        s.exit(ri16(0b001100100, 8, 0), 0x100, &mut NoIntrinsics),
        (0x120, Flow::Jump)
    );
    assert_eq!(
        s.exit(ri16(0b001100100, 0xFFFF, 0), 0, &mut NoIntrinsics).0,
        0x3_FFFC
    );
    // bra: I16 || 0b00 sign-extended, masked by LSLR.
    assert_eq!(s.run(ri16(0b001100000, 0x0400, 0), 0x500), 0x1000);
    assert_eq!(s.run(ri16(0b001100000, 0xFFFF, 0), 0x500), 0x3_FFFC);
    // brsl: link in RT's preferred slot, the rest zero; a call.
    s.set(0, u128::MAX);
    assert_eq!(
        s.exit(ri16(0b001100110, 0x10, 0), 0x200, &mut NoIntrinsics),
        (0x240, Flow::Call { ret: 0x204 })
    );
    assert_eq!(s.r(0), pref(0x204));
    assert_eq!(
        s.exit(ri16(0b001100110, 0x1, 126), 0x3c4, &mut NoIntrinsics),
        (0x3c8, Flow::Jump)
    );
    assert_eq!(s.r(126), pref(0x3c8));
    // brasl from the last word: the link wraps to 0.
    assert_eq!(
        s.exit(ri16(0b001100010, 0x40, 9), 0x3_FFFC, &mut NoIntrinsics),
        (0x100, Flow::Call { ret: 0 })
    );
    assert_eq!(s.r(9), 0);
}

#[test]
fn conditional_branches_test_the_preferred_slot() {
    // brz, brnz on the word; brhz, brhnz on its rightmost halfword.
    let cases: &[(u32, u128, bool)] = &[
        (0b001000000, 0, true),
        (0b001000000, pref(1), false),
        (0b001000000, 1, true), // only the preferred slot counts
        (0b001000010, pref(0x8000_0000), true),
        (0b001000010, 0, false),
        (0b001000100, pref(0x1234_0000), true),
        (0b001000100, pref(0x0000_0001), false),
        (0b001000110, pref(0x0000_8000), true),
        (0b001000110, pref(0xFFFF_0000), false),
    ];
    for &(op, rt, taken) in cases {
        let mut s = Spu::new();
        s.set(7, rt);
        let want = if taken { 0x80 } else { 0x104 };
        assert_eq!(
            s.run(ri16(op, 0xFFE0, 7), 0x100),
            want,
            "op {op:#b} rt {rt:#x}"
        );
    }
}

#[test]
fn indirect_branches() {
    let bi = |op: u32, de: u32, ra: u8, rt: u8| {
        (op << 21) | (de << 18) | (u32::from(ra) << 7) | u32::from(rt)
    };
    let mut s = Spu::new();
    // bi: RA's preferred slot, word aligned, in local store.
    s.set(3, pref(0x0004_1237));
    assert_eq!(
        s.exit(bi(0b00110101000, 0, 3, 0), 0x100, &mut NoIntrinsics),
        (0x1234, Flow::Jump)
    );
    // bi through r0 is a return.
    s.set(0, pref(0x400));
    assert_eq!(
        s.exit(bi(0b00110101000, 0, 0, 0), 0x100, &mut NoIntrinsics),
        (0x400, Flow::Return)
    );
    // bisl: a call with the link.
    assert_eq!(
        s.exit(bi(0b00110101001, 0, 3, 5), 0x100, &mut NoIntrinsics),
        (0x1234, Flow::Call { ret: 0x104 })
    );
    assert_eq!(s.r(5), pref(0x104));
    // biz, binz, bihz, bihnz.
    for (op, rt, taken) in [
        (0b00100101000u32, 0u128, true),
        (0b00100101000, pref(5), false),
        (0b00100101001, pref(5), true),
        (0b00100101010, pref(0x5_0000), true),
        (0b00100101011, pref(0x5_0000), false),
    ] {
        s.set(6, rt);
        let want = if taken { 0x1234 } else { 0x104 };
        assert_eq!(s.run(bi(op, 0, 3, 6), 0x100), want, "op {op:#b}");
    }
    // E enables and D disables interrupts at the target, when taken.
    let mut ch = Channels::default();
    s.set(6, 0);
    s.exit(bi(0b00100101000, 0b001, 3, 6), 0x100, &mut ch);
    s.exit(bi(0b00110101000, 0b010, 3, 0), 0x100, &mut ch);
    assert_eq!(
        ch.calls,
        vec![(SET_INTERRUPTS, vec![1, 1]), (SET_INTERRUPTS, vec![1, 0])]
    );
    // E and D both set is reserved.
    assert!(matches!(
        lift_word(bi(0b00110101000, 0b011, 3, 0), 0),
        Err(LiftError::Undefined(Encoding::Bi))
    ));
}

#[test]
fn bisled_takes_the_branch_on_an_event() {
    let w = (0b00110101011u32 << 21) | (3 << 7) | 4;
    for event in [false, true] {
        let mut s = Spu::new();
        s.set(3, pref(0x2000));
        let mut ch = Channels {
            event,
            ..Channels::default()
        };
        let (next, _) = s.exit(w, 0x300, &mut ch);
        assert_eq!(next, if event { 0x2000 } else { 0x304 });
        assert_eq!(s.r(4), pref(0x304), "the link is written either way");
    }
}

#[test]
fn iret_returns_to_srr0() {
    let mut s = Spu::new();
    s.st.regs[regs::SRR0.index()] = 0x1230;
    assert_eq!(s.run(0b00110101010 << 21, 0x100), 0x1230);
}

#[test]
fn halts_stop_at_the_instruction_when_the_condition_holds() {
    // heq, hgt (signed), hlgt (unsigned) on the preferred slots; heqi,
    // hgti, hlgti against I10. RT is a false target.
    let cases: &[(u32, u128, u128, bool)] = &[
        (rr(0b01111011000, 4, 3, 9), pref(7), pref(7), true),
        (rr(0b01111011000, 4, 3, 9), pref(7), pref(8), false),
        (
            rr(0b01001011000, 4, 3, 9),
            pref(0xFFFF_FFFF),
            pref(1),
            false,
        ),
        (rr(0b01011011000, 4, 3, 9), pref(0xFFFF_FFFF), pref(1), true),
        (ri10(0b01111111, 0x3FF, 3, 9), pref(0xFFFF_FFFF), 0, true),
        (ri10(0b01001111, 0x3FF, 3, 9), pref(0), 0, true),
        (ri10(0b01011111, 0x3FF, 3, 9), pref(0), 0, false),
    ];
    for &(w, a, b, halts) in cases {
        let mut s = Spu::new();
        s.set(3, a);
        s.set(4, b);
        s.set(9, 0x55);
        let (next, flow) = s.exit(w, 0x100, &mut NoIntrinsics);
        if halts {
            assert_eq!((next, flow), (0x100, Flow::Trap(HALT)), "{w:#010x}");
        } else {
            assert_eq!((next, flow), (0x104, Flow::Jump), "{w:#010x}");
        }
        assert_eq!(s.r(9), 0x55);
    }
}

#[test]
fn stops_trap_after_the_instruction_with_the_signal() {
    let mut s = Spu::new();
    assert_eq!(
        s.exit(0x2000, 0x100, &mut NoIntrinsics),
        (0x104, Flow::Trap(STOP | 0x2000))
    );
    assert_eq!(
        s.exit(0x3FFF, 0x3_FFFC, &mut NoIntrinsics),
        (0, Flow::Trap(STOP | 0x3FFF))
    );
    assert_eq!(
        s.exit(0b00101000000 << 21, 0x100, &mut NoIntrinsics),
        (0x104, Flow::Trap(STOP | STOPD))
    );
}

#[test]
fn hints_nops_and_sprs_change_nothing_but_mfspr() {
    let mut s = Spu::new();
    for r in 0..128 {
        s.set(r, u128::from(r) * 0x0101_0101_0101_0101);
    }
    let before = s.st.regs.clone();
    for w in [
        (0b00110101100u32 << 21) | 0x1_FFFF, // hbr
        (0b0001000 << 25) | 0x1FF_FFFF,      // hbra
        (0b0001001 << 25) | 0x1FF_FFFF,      // hbrr
        0b00000000001 << 21,                 // lnop
        0b01000000001 << 21,                 // nop
        0b00000000010 << 21,                 // sync
        0b00000000011 << 21,                 // dsync
        (0b00100001100 << 21) | 5,           // mtspr
    ] {
        assert_eq!(s.run(w, 0x100), 0x104, "{w:#010x}");
    }
    assert_eq!(s.st.regs, before);
    // mfspr gives zero: the Cell BE's SPU defines no SPRs.
    s.run((0b00000001100 << 21) | (3 << 7) | 5, 0x100);
    assert_eq!(s.r(5), 0);
}

#[test]
fn channel_instructions_call_the_runtime() {
    let mut s = Spu::new();
    let mut ch = Channels::default();
    s.set(8, 0x1122_3344_5566_7788_99AA_BBCC_DDEE_FF00);
    s.exit((0b00000001101 << 21) | (29 << 7) | 4, 0, &mut ch); // rdch $4, 29
    assert_eq!(s.r(4), 0xAAAA_0000_0000_0000_0000_0000_0000_001D);
    s.exit((0b00000001111 << 21) | (21 << 7) | 5, 0, &mut ch); // rchcnt $5, 21
    assert_eq!(s.r(5), pref(0x40 + 21));
    s.exit((0b00100001101 << 21) | (28 << 7) | 8, 0, &mut ch); // wrch 28, $8
    assert_eq!(
        ch.calls,
        vec![
            (RDCH, vec![29]),
            (RCHCNT, vec![21]),
            (WRCH, vec![28, 0x1122_3344_5566_7788_99AA_BBCC_DDEE_FF00]),
        ]
    );
}
