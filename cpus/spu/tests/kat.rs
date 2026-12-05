//! The lifted SPU instructions on the IR interpreter against known
//! answers: the cases the SPU ISA 1.2 states outright (the generate-controls
//! masks, `shufb`'s constant selectors, the form-select-mask examples), and
//! every encoding against a reference written here from the ISA's register
//! transfer language, independently of the Sail model, over random and
//! edge-case operands.

use relift_cpu_spu::{Encoding, decode, lift_word, regs};
use relift_ir::interp::{self, Error, FlatMemory, Intrinsics, State};

struct NoIntrinsics;

impl Intrinsics for NoIntrinsics {
    fn call(&mut self, name: &'static str, _a: &[u128]) -> Result<u128, Error> {
        Err(Error::UnknownIntrinsic(name))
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
        let l = lift_word(word, pc).unwrap_or_else(|e| panic!("{word:#010x}: {e}"));
        l.block.verify().expect("verifies");
        interp::run(&l.block, &mut self.st, &mut self.mem, &mut NoIntrinsics)
            .expect("runs")
            .next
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
    // The memory and constant forms have their own tests above.
    for (enc, class) in &skipped {
        assert!(
            matches!(*class, "ldst" | "const"),
            "{enc:?} ({class}) has no reference"
        );
    }
    assert_eq!(checked + skipped.len(), 112);
    assert_eq!(skipped.len(), 14);
}
