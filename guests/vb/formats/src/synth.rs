//! Synthetic cartridge images for tests and tools; never game data.

use crate::header::{HEADER_FROM_END, TITLE_LEN, VECTORS};

/// What a synthetic image looks like.
#[derive(Clone, Debug)]
pub struct Spec {
    /// The image length.
    pub len: usize,
    /// The title bytes, at most 20 (Shift-JIS).
    pub title: Vec<u8>,
    /// The maker code.
    pub maker: [u8; 2],
    /// The game code.
    pub game_code: [u8; 4],
    /// The version byte.
    pub version: u8,
}

impl Default for Spec {
    fn default() -> Spec {
        Spec {
            len: 64 * 1024,
            title: b"SYNTH TEST".to_vec(),
            maker: *b"ZZ",
            game_code: *b"VSYN",
            version: 0,
        }
    }
}

/// The V810 encoding of `jr disp26` at `from` to `to`.
#[must_use]
pub fn jr(from: u32, to: u32) -> [u8; 4] {
    let d = to.wrapping_sub(from) & 0x03FF_FFFE;
    let hi = (0x2Au16 << 10) | ((d >> 16) as u16 & 0x3FF);
    let lo = d as u16;
    let mut b = [0u8; 4];
    b[..2].copy_from_slice(&hi.to_le_bytes());
    b[2..].copy_from_slice(&lo.to_le_bytes());
    b
}

/// Build an image from `spec`: a pattern filler, the header, and in every
/// vector slot a `jr` to the start of the ROM.
#[must_use]
pub fn rom(spec: &Spec) -> Vec<u8> {
    let mut r: Vec<u8> = (0..spec.len).map(|i| (i % 251) as u8).collect();
    if r.len() < HEADER_FROM_END {
        return r;
    }
    let h = r.len() - HEADER_FROM_END;
    r[h..h + TITLE_LEN].fill(0x20);
    let n = spec.title.len().min(TITLE_LEN);
    r[h..h + n].copy_from_slice(&spec.title[..n]);
    r[h + 0x14..h + 0x19].fill(0);
    r[h + 0x19..h + 0x1B].copy_from_slice(&spec.maker);
    r[h + 0x1B..h + 0x1F].copy_from_slice(&spec.game_code);
    r[h + 0x1F] = spec.version;
    let len = r.len();
    for v in &VECTORS {
        let at = len - (0x1_0000_0000u64 - u64::from(v.address)) as usize;
        let start = (0x1_0000_0000u64 - len as u64) as u32;
        r[at..at + 16].fill(0);
        r[at..at + 4].copy_from_slice(&jr(v.address, start));
    }
    r
}

/// The interrupt counter, the results and the marker of [`homebrew`]'s
/// program, as offsets in work RAM (`0x05000000`).
pub mod homebrew_ram {
    /// Timer interrupts the handler counted.
    pub const COUNT: u32 = 0x0;
    /// The count the main loop saw reach 5.
    pub const SEEN: u32 = 0x4;
    /// 0x5A once the VIP's FRAMESTART flag was seen.
    pub const FRAME: u32 = 0x8;
    /// The count after one HALT.
    pub const AFTER_HALT: u32 = 0xC;
    /// The case the jump table chose, plus 0x10.
    pub const CASE: u32 = 0x10;
}

/// A synthetic homebrew image of `len` bytes (at least 4 KiB): the reset
/// vector goes to a program at ROM offset 0x100 that sets the stack, the
/// timer (reload 9, interrupt on) and the PSW, waits until the timer
/// handler (vector 0xFFFFFE10, which counts in work RAM and clears the
/// timer's zero flag) has counted 5, clears the VIP's flags and polls its
/// FRAMESTART flag, waits once in HALT, picks a case from a jump table
/// with an index read from the game pad register and bounded by a compare,
/// and halts in a loop. Every other vector slot holds `RETI`.
#[must_use]
pub fn homebrew(len: usize) -> Vec<u8> {
    use crate::asm::{Asm, cond};
    use homebrew_ram as w;
    let mut r = rom(&Spec {
        len,
        ..Spec::default()
    });
    let rom_at = |off: u32| 0x0700_0000 + off;
    let main = rom_at(0x100);
    let handler = rom_at(0x400);
    let table = rom_at(0x600);
    for v in &VECTORS {
        let mut a = Asm::new(v.address);
        match v.address {
            0xFFFF_FFF0 => a.li(main, 1).jmp(1),
            0xFFFF_FE10 => a.li(handler, 1).jmp(1),
            _ => a.reti(),
        };
        a.place(&mut r);
    }
    let (sp, wram, hw, vip) = (3, 10, 12, 15);
    let mut m = Asm::new(main);
    m.movhi(0x0501, 0, sp)
        .movhi(0x0500, 0, wram)
        .st_w(0, w::COUNT as i16, wram)
        .movhi(0x0200, 0, hw)
        .mov_i(9, 13)
        .st_b(13, 0x18, hw)
        .st_b(0, 0x1C, hw)
        .mov_i(13, 13)
        .st_b(13, 0x20, hw)
        .ldsr(0, 5);
    let loop1 = m.here();
    m.ld_w(w::COUNT as i16, wram, 14)
        .cmp_i(5, 14)
        .b(cond::L, loop1)
        .st_w(14, w::SEEN as i16, wram)
        .li(0x0005_F800, vip)
        .mov_i(-1, 16)
        .st_h(16, 4, vip);
    let loop2 = m.here();
    m.ld_h(0, vip, 16)
        .andi(0x10, 16, 17)
        .b(cond::E, loop2)
        .movea(0x5A, 0, 18)
        .st_w(18, w::FRAME as i16, wram)
        .halt()
        .ld_w(w::COUNT as i16, wram, 19)
        .st_w(19, w::AFTER_HALT as i16, wram)
        .ld_b(0x10, hw, 20)
        .andi(3, 20, 20)
        .cmp_i(3, 20);
    let skip_at = m.here();
    m.b(cond::NL, 0)
        .shl_i(2, 20)
        .movhi(0x0700, 20, 21)
        .ld_w(0x600, 21, 22)
        .jmp(22);
    let mut cases = Vec::new();
    let mut done_jrs = Vec::new();
    for k in 0..3u16 {
        cases.push(m.here());
        m.movea(0x10 + k, 0, 23).st_w(23, w::CASE as i16, wram);
        done_jrs.push(m.here());
        m.jr(0);
    }
    let done = m.here();
    m.halt().b(cond::R, done);
    let mut fix = |at: u32, f: &dyn Fn(&mut Asm)| {
        let mut a = Asm::new(at);
        f(&mut a);
        let o = (at - main) as usize;
        m.bytes[o..o + a.bytes.len()].copy_from_slice(&a.bytes);
    };
    fix(skip_at, &|a: &mut Asm| {
        a.b(cond::NL, done);
    });
    for j in done_jrs {
        fix(j, &|a: &mut Asm| {
            a.jr(done);
        });
    }
    m.place(&mut r);
    let mut t = Asm::new(table);
    for c in &cases {
        t.word(*c);
    }
    t.place(&mut r);
    let mut h = Asm::new(handler);
    h.add_i(-8, sp)
        .st_w(6, 0, sp)
        .st_w(7, 4, sp)
        .movhi(0x0500, 0, 6)
        .ld_w(w::COUNT as i16, 6, 7)
        .add_i(1, 7)
        .st_w(7, w::COUNT as i16, 6)
        .movhi(0x0200, 0, 6)
        .mov_i(13, 7)
        .st_b(7, 0x20, 6)
        .ld_w(0, sp, 6)
        .ld_w(4, sp, 7)
        .add_i(8, sp)
        .reti();
    h.place(&mut r);
    r
}
