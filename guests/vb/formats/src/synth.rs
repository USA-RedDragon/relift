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

/// One step of a sound program: a byte written to a VSU address, then a wait
/// of `wait` timer periods ([`VSU_UNIT_CLOCKS`] each) before the next step.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct VsuStep {
    /// The address, in the VSU's range at `0x01000000`.
    pub addr: u32,
    /// The byte.
    pub value: u8,
    /// Timer periods to wait after the write.
    pub wait: u16,
}

/// One case of [`vsu_cases`]: its name, its steps, and for a control case
/// the case it imitates with one register changed.
#[derive(Clone, Debug)]
pub struct VsuCase {
    /// The name.
    pub name: &'static str,
    /// The writes, the last one followed by the case's whole wait.
    pub steps: Vec<VsuStep>,
    /// The case this one imitates, for a control case.
    pub control: Option<&'static str>,
}

/// CPU clocks of one wait period of a sound program: 200 counts of the
/// timer's 100 us period (reload 200, see [`vsu`]), 20 ms.
pub const VSU_UNIT_CLOCKS: u64 = 400_000;

/// Timer periods each case of [`vsu_cases`] plays for.
pub const VSU_CASE_UNITS: u16 = 25;

/// Timer periods of silence after each case.
pub const VSU_GAP_UNITS: u16 = 3;

const VSU: u32 = 0x0100_0000;

fn reg(ch: u32, r: u32) -> u32 {
    VSU + 0x400 + 0x40 * ch + r
}

fn w(addr: u32, value: u8) -> VsuStep {
    VsuStep {
        addr,
        value,
        wait: 0,
    }
}

fn tone(ch: u32, freq: u16, lrv: u8, ev0: u8, ev1: u8, ram: u8, intv: u8) -> Vec<VsuStep> {
    let mut v = vec![
        w(reg(ch, 0x08), freq as u8),
        w(reg(ch, 0x0C), (freq >> 8) as u8),
        w(reg(ch, 0x04), lrv),
        w(reg(ch, 0x10), ev0),
        w(reg(ch, 0x14), ev1),
    ];
    if ch < 5 {
        v.push(w(reg(ch, 0x18), ram));
    }
    v.push(w(reg(ch, 0x00), intv));
    v
}

fn with_swp(mut v: Vec<VsuStep>, swp: u8) -> Vec<VsuStep> {
    let at = v.len() - 1;
    v.insert(at, w(reg(4, 0x1C), swp));
    v
}

/// The wave tables and the modulation table every case reads: a rising
/// ramp, a square, a triangle, a falling ramp and a pulse; the modulation
/// table swings from +15 to -16.
#[must_use]
pub fn vsu_tables() -> Vec<VsuStep> {
    let mut v = Vec::new();
    for i in 0..32u32 {
        let s = [
            (2 * i) as u8,
            if i < 16 { 0 } else { 63 },
            (if i < 16 { 4 * i } else { 4 * (31 - i) }) as u8,
            (63 - 2 * i) as u8,
            if i < 8 { 63 } else { 8 },
        ];
        for (n, b) in s.iter().enumerate() {
            v.push(w(VSU + 0x80 * n as u32 + 4 * i, *b));
        }
        let m = if i < 16 { i as i8 } else { 15 - i as i8 };
        v.push(w(VSU + 0x280 + 4 * i, m as u8));
    }
    v
}

/// The cases a VSU comparison plays: each wave channel alone, stereo
/// levels, a decaying, a growing and a repeating envelope, the interval's
/// auto-off, channel 5's sweep up and down and its modulation once and
/// repeated, the noise channel with each tap, all six channels together,
/// and a control that differs from the first case in its frequency's low
/// byte.
#[must_use]
pub fn vsu_cases() -> Vec<VsuCase> {
    let mut c = Vec::new();
    let names = ["wave1", "wave2", "wave3", "wave4", "wave5"];
    for (ch, name) in names.iter().enumerate() {
        c.push(VsuCase {
            name,
            steps: tone(
                ch as u32,
                0x600 + 0x30 * ch as u16,
                0xFF,
                0xF0,
                0,
                ch as u8,
                0x80,
            ),
            control: None,
        });
    }
    let one = |name, steps| VsuCase {
        name,
        steps,
        control: None,
    };
    c.push(one("stereo", tone(1, 0x5C0, 0xF3, 0xF0, 0, 2, 0x80)));
    c.push(one("env_decay", tone(0, 0x640, 0xFF, 0xF1, 0x01, 0, 0x80)));
    c.push(one("env_grow", tone(2, 0x680, 0xFF, 0x2A, 0x01, 2, 0x80)));
    c.push(one("env_repeat", tone(3, 0x6C0, 0xFF, 0xD8, 0x03, 3, 0x80)));
    c.push(one("interval", tone(1, 0x700, 0xFF, 0xF0, 0, 1, 0xA0 | 9)));
    c.push(one(
        "sweep_up",
        with_swp(tone(4, 0x200, 0xFF, 0xF0, 0x40, 0, 0x80), 0x20 | 0x08 | 3),
    ));
    c.push(one(
        "sweep_down",
        with_swp(tone(4, 0x700, 0xFF, 0xF0, 0x40, 2, 0x80), 0x80 | 0x30 | 2),
    ));
    c.push(one(
        "mod_once",
        with_swp(tone(4, 0x400, 0xFF, 0xF0, 0x50, 0, 0x80), 0x40),
    ));
    c.push(one(
        "mod_repeat",
        with_swp(tone(4, 0x400, 0xFF, 0xF0, 0x70, 0, 0x80), 0x40),
    ));
    let taps = [
        "noise0", "noise1", "noise2", "noise3", "noise4", "noise5", "noise6", "noise7",
    ];
    for (t, name) in taps.iter().enumerate() {
        c.push(one(
            name,
            tone(5, 0x7E0, 0xFF, 0xF0, (t as u8) << 4, 0, 0x80),
        ));
    }
    let mut all = Vec::new();
    for ch in 0..5u32 {
        all.extend(tone(
            ch,
            0x500 + 0x40 * ch as u16,
            0x99,
            0xF0,
            0,
            ch as u8,
            0x80,
        ));
    }
    all.extend(tone(5, 0x7C0, 0x55, 0xF0, 0x20, 0, 0x80));
    c.push(one("all", all));
    c.push(VsuCase {
        name: "control_wave1",
        steps: tone(0, 0x601, 0xFF, 0xF0, 0, 0, 0x80),
        control: Some("wave1"),
    });
    c
}

/// The steps of the whole program of [`vsu`]: the tables, then each case
/// followed by its wait and a stop of every channel, with the start of each
/// case in output samples (one per 480 CPU clocks) from power on, and its
/// length.
#[must_use]
pub fn vsu_program(cases: &[VsuCase]) -> (Vec<VsuStep>, Vec<(u64, u64)>) {
    let stop = VsuStep {
        addr: VSU + 0x580,
        value: 1,
        wait: VSU_GAP_UNITS,
    };
    let mut steps = vsu_tables();
    steps.push(stop);
    let mut units: u64 = u64::from(VSU_GAP_UNITS);
    let mut spans = Vec::new();
    let unit = VSU_UNIT_CLOCKS / 480;
    for c in cases {
        let mut s = c.steps.clone();
        if let Some(last) = s.last_mut() {
            last.wait = VSU_CASE_UNITS;
        }
        spans.push((units * unit, u64::from(VSU_CASE_UNITS) * unit));
        steps.extend(s);
        steps.push(stop);
        units += u64::from(VSU_CASE_UNITS + VSU_GAP_UNITS);
    }
    (steps, spans)
}

/// A synthetic image of `len` bytes (at least 64 KiB) that plays `steps`
/// from power on and then waits forever. The program at ROM offset 0x120
/// starts the timer (reload 200, 100 us periods, no interrupt) and walks a
/// table at offset 0x1000 of 8-byte records (address, value as a halfword,
/// wait as a halfword; address 0 ends it): it stores the value's low byte at
/// the address, then for each period of the wait polls TCR's zero status
/// and clears it. Every vector slot but reset holds `RETI`.
#[must_use]
pub fn vsu(len: usize, steps: &[VsuStep]) -> Vec<u8> {
    use crate::asm::{Asm, cond};
    let mut r = rom(&Spec {
        len,
        title: b"VSU CASES".to_vec(),
        ..Spec::default()
    });
    let at = |off: u32| 0x0700_0000 + off;
    let (end, main, table) = (at(0x100), at(0x120), at(0x1000));
    for v in &VECTORS {
        let mut a = Asm::new(v.address);
        if v.address == 0xFFFF_FFF0 {
            a.li(main, 1).jmp(1);
        } else {
            a.reti();
        }
        a.place(&mut r);
    }
    let (tp, addr, val, wait, hw, t) = (10, 11, 12, 13, 14, 15);
    let mut e = Asm::new(end);
    let poll_end = e.here();
    e.ld_b(0x20, hw, t)
        .andi(2, t, t)
        .b(cond::E, poll_end)
        .movea(5, 0, t)
        .st_b(t, 0x20, hw)
        .jr(poll_end);
    e.place(&mut r);
    let mut m = Asm::new(main);
    m.movhi(0x0200, 0, hw)
        .movea(200, 0, t)
        .st_b(t, 0x18, hw)
        .st_b(0, 0x1C, hw)
        .movea(1, 0, t)
        .st_b(t, 0x20, hw)
        .li(table, tp);
    let next = m.here();
    m.ld_w(0, tp, addr)
        .cmp_i(0, addr)
        .b(cond::E, end)
        .ld_h(4, tp, val)
        .ld_h(6, tp, wait)
        .st_b(val, 0, addr)
        .add_i(8, tp);
    let check = m.here();
    m.cmp_i(0, wait).b(cond::E, next);
    let poll = m.here();
    m.ld_b(0x20, hw, t)
        .andi(2, t, t)
        .b(cond::E, poll)
        .movea(5, 0, t)
        .st_b(t, 0x20, hw)
        .add_i(-1, wait)
        .jr(check);
    m.place(&mut r);
    let mut tab = Asm::new(table);
    for s in steps {
        tab.word(s.addr)
            .word(u32::from(s.value) | (u32::from(s.wait) << 16));
    }
    tab.word(0).word(0);
    tab.place(&mut r);
    r
}

/// One probe of [`timing`]: the address its loop reads from (or writes to),
/// the WCR value it runs under, whether the instruction cache is on and
/// whether the loop is a pair of stores instead of a load.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct TimingProbe {
    /// The probe's name.
    pub name: &'static str,
    /// The address each pass of the loop reads a byte from, or writes two
    /// bytes to.
    pub addr: u32,
    /// The value written to WCR before the loop.
    pub wcr: u8,
    /// Whether CHCW's ICE is set for the loop.
    pub cache: bool,
    /// Whether each pass is `st.b`, `st.b`, `add -1`, `mov`, `bne` (a store
    /// right after exactly one store, which NEC's note 3 and Mednafen
    /// charge differently) instead of `ld.b`, `add -1`, `bne`.
    pub stores: bool,
}

impl TimingProbe {
    /// The passes of the probe's loop in [`timing`]: [`TIMING_PASSES`],
    /// or 13 for the stores, whose 11 clocks a pass need 13 passes to make
    /// a whole number of VSU ticks.
    #[must_use]
    pub fn passes(&self) -> u16 {
        if self.stores { 13 } else { TIMING_PASSES }
    }
}

/// Passes of a load loop in [`timing`]. With the cache off, 9 clocks a pass
/// and the marks around 15 passes make a whole number of VSU ticks. With
/// the cache on, fills and branch alignment make the tick phase matter.
pub const TIMING_PASSES: u16 = 15;

/// The probes of [`timing`], in order: the ROM under both WCR settings,
/// work RAM, VIP memory and the VSU with the cache off, the ROM with the
/// cache on, then pairs of stores to work RAM with the cache off again.
pub const TIMING_PROBES: [TimingProbe; 7] = [
    TimingProbe {
        name: "rom_wait2",
        addr: 0x0700_0000,
        wcr: 0,
        cache: false,
        stores: false,
    },
    TimingProbe {
        name: "rom_wait1",
        addr: 0x0700_0000,
        wcr: 1,
        cache: false,
        stores: false,
    },
    TimingProbe {
        name: "wram",
        addr: 0x0500_0000,
        wcr: 0,
        cache: false,
        stores: false,
    },
    TimingProbe {
        name: "vip",
        addr: 0x0000_0000,
        wcr: 0,
        cache: false,
        stores: false,
    },
    TimingProbe {
        name: "vsu",
        addr: 0x0100_0000,
        wcr: 0,
        cache: false,
        stores: false,
    },
    TimingProbe {
        name: "rom_cached",
        addr: 0x0700_0000,
        wcr: 0,
        cache: true,
        stores: false,
    },
    TimingProbe {
        name: "store_pair",
        addr: 0x0500_0000,
        wcr: 0,
        cache: false,
        stores: true,
    },
];

/// A synthetic image of `len` bytes (at least 64 KiB) that times
/// [`TIMING_PROBES`]: for each it sets WCR (and CHCW when the probe's cache
/// setting differs from the last), writes 0 to the VSU's stop register
/// (`0x01000580`, a no-op mark the VSU write log shows with its tick), runs
/// the probe's passes ([`TimingProbe::passes`]) of its loop, writes the mark
/// again and goes on; then it halts forever. The ticks between a probe's
/// two marks are its loop's clocks over 4.
#[must_use]
pub fn timing(len: usize) -> Vec<u8> {
    use crate::asm::{Asm, cond};
    let mut r = rom(&Spec {
        len,
        ..Spec::default()
    });
    let start = (0x1_0000_0000u64 - len as u64) as u32;
    let (vsu, hw, addr, n, t, v) = (10, 14, 11, 13, 15, 12);
    let mut a = Asm::new(start);
    a.movhi(0x0200, 0, hw).movhi(0x0100, 0, vsu);
    let mut cache = false;
    for p in &TIMING_PROBES {
        if p.cache != cache {
            a.movea(if p.cache { 2 } else { 0 }, 0, v).ldsr(v, 24);
            cache = p.cache;
        }
        a.li(p.addr, addr)
            .movea(u16::from(p.wcr), 0, v)
            .st_b(v, 0x24, hw)
            .movea(p.passes(), 0, n)
            .st_b(0, 0x580, vsu);
        let pass = a.here();
        probe_pass(&mut a, p, addr, t).b(cond::NE, pass);
        a.st_b(0, 0x580, vsu);
    }
    let wait = a.here();
    a.halt().b(cond::R, wait);
    a.place(&mut r);
    r
}

/// One pass of `p`'s loop up to its branch, reading or writing at `addr`
/// with scratch register `t`; the pass counter is r13.
fn probe_pass<'a>(
    a: &'a mut crate::asm::Asm,
    p: &TimingProbe,
    addr: u16,
    t: u16,
) -> &'a mut crate::asm::Asm {
    if p.stores {
        a.st_b(t, 0, addr)
            .st_b(t, 1, addr)
            .add_i(-1, 13)
            .mov_i(0, t)
    } else {
        a.ld_b(0, addr, t).add_i(-1, 13)
    }
}

/// Passes of each loop of [`timing_hw`]: enough that the timer's 20 us
/// counts (400 CPU clocks) resolve a pass's clocks to about a fiftieth.
pub const TIMING_HW_PASSES: u16 = 20_000;

/// The bytes [`timing_hw`] writes at the start of cartridge RAM once every
/// probe has run.
pub const TIMING_HW_MAGIC: [u8; 4] = *b"VBT1";

/// A synthetic image of `len` bytes (at least 64 KiB) for running
/// [`TIMING_PROBES`] on a console, where no write log exists: it waits the
/// 200 us work RAM needs and makes its 8 dummy reads, starts the timer at
/// 0xFFFF counting every 20 us with no interrupt, and for each probe sets
/// WCR (and CHCW), reads the timer's counter (TLR, then THR), runs
/// [`TIMING_HW_PASSES`] passes of `ld.b`, `add -1`, `bne` reading the
/// probe's address, and reads the counter again. The four counter bytes of
/// probe `i` (before low, before high, after low, after high) go to
/// cartridge RAM at `0x06000000 + 2 * (4 + 4 * i + k)`, one byte in each
/// halfword so the layout holds whether the cartridge's RAM is on the low
/// byte lane only or on both; [`TIMING_HW_MAGIC`] goes to bytes 0 to 3 the
/// same way when every probe is done. Then it halts forever.
#[must_use]
pub fn timing_hw(len: usize) -> Vec<u8> {
    use crate::asm::{Asm, cond};
    let mut r = rom(&Spec {
        len,
        ..Spec::default()
    });
    let start = (0x1_0000_0000u64 - len as u64) as u32;
    let (hw, sram, wram, addr, n, t, v) = (14, 16, 17, 11, 13, 15, 12);
    let mut a = Asm::new(start);
    a.movhi(0x0200, 0, hw)
        .movhi(0x0600, 0, sram)
        .movhi(0x0500, 0, wram)
        .movea(1000, 0, n);
    let delay = a.here();
    a.add_i(-1, n).b(cond::NE, delay);
    for k in 0..8 {
        a.ld_b(k, wram, t);
    }
    a.movea(0xFF, 0, v)
        .st_b(v, 0x18, hw)
        .st_b(v, 0x1C, hw)
        .movea(0x11, 0, v)
        .st_b(v, 0x20, hw);
    let mut cache = false;
    for (i, p) in TIMING_PROBES.iter().enumerate() {
        let at = |k: usize| (2 * (4 + 4 * i + k)) as i16;
        if p.cache != cache {
            a.movea(if p.cache { 2 } else { 0 }, 0, v).ldsr(v, 24);
            cache = p.cache;
        }
        a.li(p.addr, addr)
            .movea(u16::from(p.wcr), 0, v)
            .st_b(v, 0x24, hw)
            .movea(TIMING_HW_PASSES, 0, n)
            .ld_b(0x18, hw, t)
            .st_b(t, at(0), sram)
            .ld_b(0x1C, hw, t)
            .st_b(t, at(1), sram);
        let pass = a.here();
        probe_pass(&mut a, p, addr, t).b(cond::NE, pass);
        a.ld_b(0x18, hw, t)
            .st_b(t, at(2), sram)
            .ld_b(0x1C, hw, t)
            .st_b(t, at(3), sram);
    }
    for (k, b) in TIMING_HW_MAGIC.iter().enumerate() {
        a.movea(u16::from(*b), 0, v).st_b(v, (2 * k) as i16, sram);
    }
    let wait = a.here();
    a.halt().b(cond::R, wait);
    a.place(&mut r);
    r
}

/// The timer counts each probe of [`timing_hw`] took, read from a copy of
/// the cartridge RAM it ran with (a console's save file, or relift's), in
/// [`TIMING_PROBES`] order; `None` when the magic is missing. The bytes sit
/// at even offsets (both byte lanes) or packed (a RAM on the low lane only,
/// saved without its gaps); both layouts are tried.
#[must_use]
pub fn timing_hw_counts(sram: &[u8]) -> Option<Vec<u16>> {
    for stride in [2usize, 1] {
        let byte = |k: usize| sram.get(stride * k).copied();
        let magic: Option<Vec<u8>> = (0..4).map(byte).collect();
        if magic.as_deref() != Some(&TIMING_HW_MAGIC[..]) {
            continue;
        }
        return (0..TIMING_PROBES.len())
            .map(|i| {
                let b = |k: usize| byte(4 + 4 * i + k).map(u16::from);
                let before = b(0)? | (b(1)? << 8);
                let after = b(2)? | (b(3)? << 8);
                Some(before.wrapping_sub(after))
            })
            .collect();
    }
    None
}
