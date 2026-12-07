//! VU0 in macro mode (the R5900's COP2, `gen/vu.sail`) against a console:
//! the lines of ps2autotests' `cpu/vu0_macro` results and the basic cases
//! of `vu/upper/clip` (`tests/data/ps2autotests`) are replayed here, plus
//! known answers of the FMAC, conversions and the FDIV unit worked from
//! the VU User's Manual.
//!
//! As in `r5900_fpu.rs`, each test program's instruction sequences run
//! through the lifted templates on the IR interpreter, one instruction at
//! a time on one machine state, with VU0's data memory at 0x11004000. The
//! intrinsics a test needs stand in for the runtime: VU0 is idle (VPU-STAT
//! reads 0) and a VCALLMS or a CTC2 to FBRST or CMSAR1 is recorded.
//!
//! Not run: `lqc2`/`sqc2` (the `ldst` class has no templates yet), the
//! `TPC` line (it runs a VU0 microprogram) and the clip test's multi cases
//! (they read the clip flag inside the micro-mode pipeline).

use relift_cpu_mips::r5900::lift::{self, rt::VU0_MEM};
use relift_cpu_mips::r5900::regs;
use relift_ir::Flow;
use relift_ir::interp::{self, Error, FlatMemory, Intrinsics, State};

const PC: u32 = 0x0010_0000;

const INTEGER: &str = include_str!("data/ps2autotests/vu0_macro/integer.expected");
const TRANSFER: &str = include_str!("data/ps2autotests/vu0_macro/transfer.expected");
const CLIP: &str = include_str!("data/ps2autotests/vu_upper/clip.expected");

/// The runtime's side: VU0 idle, effects recorded.
#[derive(Default)]
struct Runtime {
    calls: Vec<(&'static str, Vec<u128>)>,
}

impl Intrinsics for Runtime {
    fn call(&mut self, name: &'static str, a: &[u128]) -> Result<u128, Error> {
        match name {
            "r5900_vu_ctrl" => Ok(0),
            "r5900_vu_set_ctrl" | "r5900_vu_callms" => {
                self.calls.push((name, a.to_vec()));
                Ok(0)
            }
            _ => Err(Error::UnknownIntrinsic(name)),
        }
    }
}

// ---- encodings

const T0: u32 = 8;
const T6: u32 = 14;

fn cop2(rs: u32, rt: u32, rd: u32, low: u32) -> u32 {
    (0x12 << 26) | (rs << 21) | (rt << 16) | (rd << 11) | low
}
fn qmfc2(rt: u32, fs: u32) -> u32 {
    cop2(1, rt, fs, 0)
}
fn cfc2(rt: u32, fs: u32) -> u32 {
    cop2(2, rt, fs, 0)
}
fn qmtc2(rt: u32, fs: u32) -> u32 {
    cop2(5, rt, fs, 0)
}
fn ctc2(rt: u32, fs: u32) -> u32 {
    cop2(6, rt, fs, 0)
}
/// A special-1 operation: `funct` with dest, ft, fs and fd.
fn s1(funct: u32, dest: u32, ft: u32, fs: u32, fd: u32) -> u32 {
    (0x12 << 26) | (1 << 25) | (dest << 21) | (ft << 16) | (fs << 11) | (fd << 6) | funct
}
/// A special-2 operation: the 7-bit `k` (the manual's opcode) with dest,
/// ft and fs.
fn s2(k: u32, dest: u32, ft: u32, fs: u32) -> u32 {
    (0x12 << 26)
        | (1 << 25)
        | (dest << 21)
        | (ft << 16)
        | (fs << 11)
        | ((k >> 2) << 6)
        | (0b11 << 4)
        | (0b11 << 2)
        | (k & 3)
}
fn lui(rt: u32, imm: u32) -> u32 {
    (0x0F << 26) | (rt << 16) | (imm & 0xFFFF)
}
fn ori(rt: u32, rs: u32, imm: u32) -> u32 {
    (0x0D << 26) | (rs << 21) | (rt << 16) | (imm & 0xFFFF)
}
fn addiu(rt: u32, rs: u32, imm: i16) -> u32 {
    (0x09 << 26) | (rs << 21) | (rt << 16) | u32::from(imm as u16)
}
fn or(rd: u32, rs: u32, rt: u32) -> u32 {
    (rs << 21) | (rt << 16) | (rd << 11) | 0x25
}
fn dsll32(rd: u32, rt: u32, sa: u32) -> u32 {
    (rt << 16) | (rd << 11) | (sa << 6) | 0x3C
}
fn pcpyld(rd: u32, rs: u32, rt: u32) -> u32 {
    (0x1C << 26) | (rs << 21) | (rt << 16) | (rd << 11) | (14 << 6) | 0x09
}
fn por(rd: u32, rs: u32, rt: u32) -> u32 {
    (0x1C << 26) | (rs << 21) | (rt << 16) | (rd << 11) | (18 << 6) | 0x29
}
/// VIADD, VISUB, VIAND, VIOR: id, is, it.
fn vint(funct: u32, id: u32, is: u32, it: u32) -> u32 {
    s1(funct, 0, it, is, id)
}
/// VIADDI it, is, imm5.
fn viaddi(it: u32, is: u32, imm: i32) -> u32 {
    s1(0x32, 0, it, is, (imm as u32) & 0x1F)
}

const DEST_XYZW: u32 = 0xF;
const VNOP: u32 = 0x2F;
const VILWR: u32 = 0x3E;
const VCLIPW: u32 = 0x1F;

/// The machine.
struct Ee {
    st: State,
    mem: FlatMemory,
    rt: Runtime,
}

impl Ee {
    fn new() -> Ee {
        let mut st = State::new(regs::regs().len());
        st.regs[regs::STATUS.index()] = 1 << 30;
        st.regs[regs::slot("VU_R").expect("R").index()] = 0x3F80_0000;
        Ee {
            st,
            mem: FlatMemory {
                base: VU0_MEM as u64,
                bytes: vec![0; 0x1000],
            },
            rt: Runtime::default(),
        }
    }

    fn exec(&mut self, word: u32) {
        let l = lift::lift(PC, word, 0).unwrap_or_else(|e| panic!("{word:#010x}: {e}"));
        l.block.verify().expect("verifies");
        let out = interp::run(&l.block, &mut self.st, &mut self.mem, &mut self.rt).expect("runs");
        assert!(
            !matches!(out.flow, Flow::Trap(_)),
            "{word:#010x} left with {:?}",
            out.flow
        );
    }

    fn gpr(&self, n: u32) -> u128 {
        self.st.regs[regs::gpr(n as u8).index()]
    }

    fn set_gpr(&mut self, n: u32, v: u128) {
        self.st.regs[regs::gpr(n as u8).index()] = v;
    }

    /// `cfc2` of control register `n`.
    fn cfc2(&mut self, n: u32) -> u32 {
        self.exec(cfc2(3, n));
        self.gpr(3) as u32
    }

    /// `lui $t0; ori $t0; ctc2 $t0, vi<n>` (`SET_VI`).
    fn set_vi(&mut self, n: u32, v: u32) {
        self.exec(lui(T0, v >> 16));
        self.exec(ori(T0, T0, v));
        self.exec(ctc2(T0, n));
    }

    /// `SET_VI_M`: vi<n> = the lane `lane` of VU0 quadword `q`, by
    /// `vilwr`.
    fn set_vi_m(&mut self, n: u32, q: u32, lane: u32) {
        self.set_vi(n, q);
        self.exec(s2(VILWR, 8 >> lane, n, n));
        self.exec(s2(VNOP, 0, 0, 0));
    }

    fn store_q(&mut self, q: u32, w: [u32; 4]) {
        for (i, x) in w.iter().enumerate() {
            let o = (q * 16) as usize + 4 * i;
            self.mem.bytes[o..o + 4].copy_from_slice(&x.to_le_bytes());
        }
    }

    /// A VF register through `qmtc2` from words, x first.
    fn set_vf(&mut self, n: u32, w: [u32; 4]) {
        self.set_gpr(2, w4(w));
        self.exec(qmtc2(2, n));
    }

    fn vf(&mut self, n: u32) -> [u32; 4] {
        self.exec(qmfc2(2, n));
        let v = self.gpr(2);
        [0, 1, 2, 3].map(|i| (v >> (32 * i)) as u32)
    }

    /// `Vu0Flags`: clears status, MAC and clip as far as CTC2 can, then
    /// reads them.
    fn flags(&mut self) -> [u32; 3] {
        self.exec(s2(VNOP, 0, 0, 0));
        for n in [16, 17, 18] {
            self.exec(ctc2(0, n));
        }
        self.exec(s2(VNOP, 0, 0, 0));
        [16, 17, 18].map(|n| self.cfc2(n))
    }

    /// `Vu0Flags::PrintChanges`.
    fn changes(&mut self, before: [u32; 3]) -> String {
        self.exec(s2(VNOP, 0, 0, 0));
        let [s, m, c] = [16, 17, 18].map(|n| self.cfc2(n));
        let [s0, m0, _] = before;
        if [s, m, c] == before {
            " (no flag changes)".into()
        } else {
            format!(
                " st=+{:04x},-{:04x}, mac=+{:04x},-{:04x}, clip={c:08x}",
                s & !s0,
                !s & s0,
                m & !m0,
                !m & m0
            )
        }
    }
}

fn w4(w: [u32; 4]) -> u128 {
    w.iter()
        .enumerate()
        .fold(0, |a, (i, &x)| a | (u128::from(x) << (32 * i)))
}

// ---- cpu/vu0_macro/integer

/// The constants of `integer.cpp` in VU0 memory, by quadword index.
const CVI: [(&str, u32, [u32; 4]); 11] = [
    ("CVI_ZERO", 0x0, [0, 0, 0, 0]),
    ("CVI_S16_MAX", 0x4, [0x7FFF, 0, 0, 0]),
    (
        "CVI_S16_MIN",
        0x8,
        [0xFFFF_8000, 0xFFFF_FFFF, 0xFFFF_FFFF, 0xFFFF_FFFF],
    ),
    ("CVI_S32_MAX", 0xC, [0x7FFF_FFFF, 0, 0, 0]),
    (
        "CVI_S32_MIN",
        0x10,
        [0x8000_0000, 0xFFFF_FFFF, 0xFFFF_FFFF, 0xFFFF_FFFF],
    ),
    ("CVI_S64_MAX", 0x14, [0xFFFF_FFFF, 0x7FFF_FFFF, 0, 0]),
    (
        "CVI_S64_MIN",
        0x18,
        [0, 0x8000_0000, 0xFFFF_FFFF, 0xFFFF_FFFF],
    ),
    (
        "CVI_NEGONE",
        0x1C,
        [0xFFFF_FFFF, 0xFFFF_FFFF, 0xFFFF_FFFF, 0xFFFF_FFFF],
    ),
    ("CVI_ONE", 0x20, [1, 0, 0, 0]),
    ("CVI_GARBAGE1", 0x24, [0x1337, 0x1338, 0x1339, 0x133A]),
    (
        "CVI_GARBAGE2",
        0x28,
        [0xDEAD_BEEF, 0xDEAD_BEEE, 0xDEAD_BEED, 0xDEAD_BEEC],
    ),
];

fn cvi(name: &str) -> u32 {
    CVI.iter().find(|c| c.0 == name).expect("constant").1
}

/// One test of `TEST_VDDD_FUNC(op)`, as `integer.cpp` prints it.
fn vddd(ee: &mut Ee, op: &str, funct: u32) -> Vec<String> {
    let mut out = vec![format!("{op}:")];
    let iii: [(u32, u32); 9] = [
        (0, 0),
        (0, 1),
        (1, 1),
        (1, 0),
        (2, 2),
        (0xFFFF_FFFF, 1),
        (0xFFFF_FFFF, 0xFFFF_FFFF),
        (0xDEAD, 0xFFFF),
        (0xDEAD, 0x0F0F),
    ];
    for (s, t) in iii {
        let f = ee.flags();
        ee.set_vi(1, 0x1337);
        ee.set_vi(2, s);
        ee.set_vi(3, t);
        ee.exec(vint(funct, 1, 2, 3));
        let r = ee.cfc2(1);
        let c = ee.changes(f);
        out.push(format!("  {op} {}, {}: {r:04x}{c}", s as i32, t as i32));
    }
    let mmm = [
        ("CVI_ZERO", "CVI_ZERO"),
        ("CVI_ZERO", "CVI_ONE"),
        ("CVI_ONE", "CVI_ZERO"),
        ("CVI_ONE", "CVI_ONE"),
        ("CVI_ONE", "CVI_NEGONE"),
        ("CVI_S16_MAX", "CVI_S16_MAX"),
        ("CVI_S16_MIN", "CVI_S16_MIN"),
        ("CVI_S32_MAX", "CVI_S32_MAX"),
        ("CVI_S32_MIN", "CVI_S32_MIN"),
        ("CVI_S64_MAX", "CVI_S64_MAX"),
        ("CVI_S64_MIN", "CVI_S64_MIN"),
        ("CVI_GARBAGE1", "CVI_GARBAGE2"),
    ];
    for (s, t) in mmm {
        let f = ee.flags();
        ee.set_vi_m(1, cvi("CVI_GARBAGE1"), 0);
        ee.set_vi_m(2, cvi(s), 0);
        ee.set_vi_m(3, cvi(t), 0);
        ee.exec(vint(funct, 1, 2, 3));
        let r = ee.cfc2(1);
        let c = ee.changes(f);
        out.push(format!("  {op} {s}, {t}: {r:04x}{c}"));
    }
    ee.set_vi(1, 0x1337);
    ee.set_vi(2, 0xDEAD);
    ee.set_vi(3, 0x7331);
    ee.exec(vint(funct, 0, 2, 3));
    ee.exec(vint(0x35, 1, 0, 0));
    out.push(format!("  {op} -> $0: {:04x}", ee.cfc2(1)));
    out.push(String::new());
    out
}

fn viaddi_test(ee: &mut Ee) -> Vec<String> {
    let mut out = vec!["viaddi:".to_string()];
    for (s, t) in [(0u32, 0i32), (1, 1), (0, 15), (0, -16), (1233, 1)] {
        let f = ee.flags();
        ee.set_vi(1, 0x1337);
        ee.set_vi(2, s);
        ee.exec(viaddi(1, 2, t));
        let r = ee.cfc2(1);
        let c = ee.changes(f);
        out.push(format!("  viaddi {s}, {t}: {r:04x}{c}"));
    }
    for (s, t) in [
        ("CVI_ZERO", 0),
        ("CVI_ZERO", 1),
        ("CVI_ONE", 0),
        ("CVI_ONE", 1),
        ("CVI_ONE", -1),
        ("CVI_S16_MAX", 15),
        ("CVI_S16_MIN", -16),
        ("CVI_S32_MAX", 15),
        ("CVI_S32_MIN", -16),
        ("CVI_S64_MAX", 15),
        ("CVI_S64_MIN", -15),
        ("CVI_GARBAGE1", 3),
    ] {
        let f = ee.flags();
        ee.set_vi_m(1, cvi("CVI_GARBAGE1"), 0);
        ee.set_vi_m(2, cvi(s), 0);
        ee.exec(viaddi(1, 2, t));
        let r = ee.cfc2(1);
        let c = ee.changes(f);
        out.push(format!("  viaddi {s}, {t}: {r:04x}{c}"));
    }
    ee.set_vi_m(1, cvi("CVI_GARBAGE1"), 1);
    ee.set_vi_m(2, cvi("CVI_GARBAGE1"), 2);
    ee.exec(viaddi(0, 2, 4));
    ee.exec(vint(0x35, 1, 0, 0));
    out.push(format!("  viaddi -> $0: {:04x}", ee.cfc2(1)));
    out.push(String::new());
    out
}

/// Counts the lines of `got` equal to `want`'s, in order; prints the rows.
fn compare(name: &str, got: &[String], want: &[&str]) -> (usize, Vec<String>) {
    let mut pass = 0;
    let mut fails = Vec::new();
    for (i, w) in want.iter().enumerate() {
        match got.get(i) {
            Some(g) if g == w => pass += 1,
            g => fails.push(format!("{name}: want {w:?}, got {g:?}")),
        }
    }
    assert_eq!(got.len(), want.len(), "{name}: line count");
    (pass, fails)
}

#[test]
fn vi_integer_ops_match_the_console() {
    let mut ee = Ee::new();
    for (_, q, w) in CVI {
        ee.store_q(q, w);
    }
    let mut got = vec!["-- TEST BEGIN".to_string()];
    got.extend(vddd(&mut ee, "viadd", 0x30));
    got.extend(viaddi_test(&mut ee));
    got.extend(vddd(&mut ee, "viand", 0x34));
    got.extend(vddd(&mut ee, "vior", 0x35));
    got.extend(vddd(&mut ee, "visub", 0x31));
    got.push("-- TEST END".into());
    let want: Vec<&str> = INTEGER.lines().collect();
    let (pass, fails) = compare("integer", &got, &want);
    let cases = want.iter().filter(|l| l.starts_with("  ")).count();
    println!(
        "vu0_macro/integer: {} of {cases} cases",
        pass - (want.len() - cases)
    );
    assert!(fails.is_empty(), "{}", fails.join("\n"));
}

// ---- cpu/vu0_macro/transfer

#[test]
fn transfers_match_the_console() {
    fn words(v: u128) -> String {
        (0..4)
            .rev()
            .map(|i| format!("{:08x}", (v >> (32 * i)) as u32))
            .collect::<Vec<_>>()
            .join(" ")
    }
    fn spread(ee: &mut Ee, r: u32, v: u32) {
        ee.set_gpr(r, u128::from(v));
        ee.exec(dsll32(T6, r, 0));
        ee.exec(or(T6, T6, r));
        ee.exec(pcpyld(r, T6, T6));
    }
    let mut ee = Ee::new();
    let mut got = Vec::new();

    ee.exec(addiu(T0, 0, -1));
    ee.exec(ctc2(T0, 21));
    spread(&mut ee, 2, 0x1234_5678);
    ee.exec(cfc2(2, 21));
    got.push(format!("cfc2: {}", words(ee.gpr(2))));
    ee.exec(cfc2(0, 21));
    ee.exec(por(2, 0, 0));
    got.push(format!("cfc2 -> $0: {}", words(ee.gpr(2))));

    for n in [0, 1, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 27, 28, 29, 31] {
        ee.exec(addiu(T0, 0, -1));
        ee.exec(ctc2(T0, n));
        got.push(format!("ctc2 -> vi{n:02}: {:08x}", ee.cfc2(n)));
    }
    // CTC2 to FBRST and CMSAR1 reach the runtime.
    let ctl: Vec<u128> = ee
        .rt
        .calls
        .iter()
        .filter(|c| c.0 == "r5900_vu_set_ctrl")
        .map(|c| c.1[0])
        .collect();
    assert_eq!(ctl, [28, 31]);

    spread(&mut ee, 2, 0x1234_5678);
    ee.exec(qmfc2(2, 0));
    got.push(format!("qmfc2: {}", words(ee.gpr(2))));
    ee.exec(qmfc2(0, 0));
    ee.exec(por(2, 0, 0));
    got.push(format!("qmfc2 -> $0: {}", words(ee.gpr(2))));
    spread(&mut ee, 2, 0x1234_5678);
    ee.exec(qmtc2(2, 1));
    ee.exec(qmfc2(2, 1));
    got.push(format!("qmtc2: {}", words(ee.gpr(2))));
    spread(&mut ee, 2, 0x1234_5678);
    ee.exec(qmtc2(2, 0));
    ee.exec(qmfc2(2, 0));
    got.push(format!("qmtc2 -> $vf0: {}", words(ee.gpr(2))));

    let want: Vec<&str> = TRANSFER
        .lines()
        .filter(|l| {
            (l.starts_with("cfc2") || l.starts_with("ctc2") || l.starts_with("qm"))
                && !l.starts_with("TPC")
        })
        .collect();
    println!(
        "vu0_macro/transfer: {} of {} result lines run",
        got.len(),
        TRANSFER.lines().filter(|l| l.contains(": ")).count()
    );
    let (_, fails) = compare("transfer", &got, &want);
    assert!(fails.is_empty(), "{}", fails.join("\n"));
}

// ---- vu/upper/clip, basic cases (VCLIPw in macro mode)

#[test]
fn clip_judgments_match_the_console() {
    const FULLPOS: [u32; 4] = [0x4000_0000; 4];
    const FULLNEG: [u32; 4] = [0xC000_0000; 4];
    const HALFPOS: [u32; 4] = [0x4000_0000, 0xC000_0000, 0x4000_0000, 0xC000_0000];
    const HALFNEG: [u32; 4] = [0xC000_0000, 0x4000_0000, 0xC000_0000, 0x4000_0000];
    const WZERO: [u32; 4] = [0; 4];
    const WNEGZERO: [u32; 4] = [0x8000_0000; 4];
    const WNEGONE: [u32; 4] = [0xBF80_0000; 4];
    const MAX: [u32; 4] = [0x7FFF_FFFF; 4];
    const MIN: [u32; 4] = [0xFFFF_FFFF; 4];
    let cases: [(&str, [u32; 4], [u32; 4]); 14] = [
        ("FULL POS x -1", FULLPOS, WNEGONE),
        ("FULL NEG x -1", FULLNEG, WNEGONE),
        ("HALF POS x -1", HALFPOS, WNEGONE),
        ("HALF NEG x -1", HALFNEG, WNEGONE),
        ("HALF NEG x  0", HALFNEG, WZERO),
        ("HALF NEG x -0", HALFNEG, WNEGZERO),
        (" 0 x -0", WZERO, WNEGZERO),
        ("-0 x  0", WNEGZERO, WZERO),
        ("FULL POS x FULL POS", FULLPOS, FULLPOS),
        ("HALF NEG x HALF NEG", HALFNEG, HALFNEG),
        ("MIN x 0", MIN, WZERO),
        ("MAX x 0", MAX, WZERO),
        ("0 x MIN", WZERO, MIN),
        ("0 x MAX", WZERO, MAX),
    ];
    let want: Vec<&str> = CLIP
        .lines()
        .filter(|l| l.starts_with("Basic test"))
        .collect();
    let mut got = Vec::new();
    assert_eq!(want.len(), cases.len());
    for (name, s, t) in &cases {
        // `Reset()` starts each program with a clear clip flag.
        let mut ee = Ee::new();
        ee.set_vf(1, *s);
        ee.set_vf(2, *t);
        ee.exec(s2(VCLIPW, 0xE, 2, 1));
        // FCGET: the low 12 bits.
        let c = ee.cfc2(18) & 0xFFF;
        got.push(format!("Basic test: {name} -> {c:04x}"));
    }
    println!("vu_upper/clip: {} basic cases", got.len());
    let (_, fails) = compare("clip", &got, &want);
    assert!(fails.is_empty(), "{}", fails.join("\n"));
}

// ---- known answers from the manual

#[test]
fn fmac_lanes_dest_mask_and_flags() {
    let mut ee = Ee::new();
    let one = 0x3F80_0000;
    let two = 0x4000_0000;
    let three = 0x4040_0000;
    ee.set_vf(1, [one, two, three, 0xBF80_0000]);
    ee.set_vf(2, [two, two, 0x8040_0000, one]);
    ee.set_vf(3, [0x1111_1111; 4]);
    // VADD.xyz vf3, vf1, vf2: w keeps its old value.
    ee.exec(s1(0x28, 0xE, 2, 1, 3));
    assert_eq!(
        ee.vf(3),
        [0x4040_0000, 0x4080_0000, 0x4040_0000, 0x1111_1111]
    );
    // VSUB.xyzw vf4, vf1, vf1: all zero, Z for each lane, status Z and SZ.
    ee.exec(s1(0x2C, DEST_XYZW, 1, 1, 4));
    assert_eq!(ee.vf(4), [0; 4]);
    assert_eq!(ee.cfc2(17), 0x000F, "MAC");
    assert_eq!(ee.cfc2(16) & 0xFFF, 0x041, "status Z and SZ");
    // VMULx.w vf5, vf1, vf2x: w = -1 * 2, S for w only.
    ee.exec(s1(0x18, 0x1, 2, 1, 5));
    assert_eq!(ee.vf(5)[3], 0xC000_0000);
    assert_eq!(ee.cfc2(17), 0x0010, "MAC S for w");
    // Overflow: Fmax * 2 clamps to Fmax with O.
    ee.set_vf(6, [0x7FFF_FFFF, 0, 0, 0]);
    ee.exec(s1(0x2A, 0x8, 2, 6, 7));
    assert_eq!(ee.vf(7)[0], 0x7FFF_FFFF);
    assert_eq!(ee.cfc2(17) & 0xF000, 0x8000, "MAC O for x");
    assert_eq!(ee.cfc2(16) & 0x208, 0x208, "status O and SO");
}

#[test]
fn acc_forms_and_outer_product() {
    let mut ee = Ee::new();
    let f = |x: f32| x.to_bits();
    ee.set_vf(1, [f(1.0), f(2.0), f(3.0), 0]);
    ee.set_vf(2, [f(4.0), f(5.0), f(6.0), 0]);
    // VOPMULA ACC, vf1, vf2; VOPMSUB vf3, vf2, vf1: vf3 = vf1 x vf2.
    ee.exec(s2(0x2E, 0xE, 2, 1));
    ee.exec(s1(0x2E, 0xE, 1, 2, 3));
    let c = ee.vf(3);
    assert_eq!(
        [c[0], c[1], c[2]],
        [
            f(2.0 * 6.0 - 3.0 * 5.0),
            f(3.0 * 4.0 - 1.0 * 6.0),
            f(1.0 * 5.0 - 2.0 * 4.0)
        ]
    );
    // VMULAx ACC, vf1, vf2x then VMADDy vf4, vf1, vf2y: vf1 * (4 + 5).
    ee.exec(s2(0x18, DEST_XYZW, 2, 1));
    ee.exec(s1(0x09, DEST_XYZW, 2, 1, 4));
    assert_eq!(ee.vf(4)[..3], [f(9.0), f(18.0), f(27.0)]);
}

#[test]
fn conversions_and_moves() {
    let mut ee = Ee::new();
    ee.set_vf(1, [16, 0xFFFF_FFF0, 1 << 12, 0x7FFF_FFFF]);
    // VITOF4: the integers over 16.
    ee.exec(s2(0x11, DEST_XYZW, 2, 1));
    let f = |x: f32| x.to_bits();
    assert_eq!(ee.vf(2), [f(1.0), f(-1.0), f(256.0), 0x4CFF_FFFF]);
    // VFTOI12 back from 1.5: 0x1800.
    ee.set_vf(3, [f(1.5), f(-1.5), 0x7FFF_FFFF, 0]);
    ee.exec(s2(0x16, DEST_XYZW, 4, 3));
    assert_eq!(ee.vf(4), [0x1800, 0xFFFF_E800, 0x7FFF_FFFF, 0]);
    // VMR32: rotate right by one lane; VMOVE.y.
    ee.set_vf(5, [1, 2, 3, 4]);
    ee.exec(s2(0x31, DEST_XYZW, 6, 5));
    assert_eq!(ee.vf(6), [2, 3, 4, 1]);
    ee.exec(s2(0x30, 0x4, 6, 1));
    assert_eq!(ee.vf(6), [2, 0xFFFF_FFF0, 4, 1]);
    // VMFIR.xyzw vf7, vi2: sign-extended VI.
    ee.set_vi(2, 0xFFFE);
    ee.exec(s2(0x3D, DEST_XYZW, 7, 2));
    assert_eq!(ee.vf(7), [0xFFFF_FFFE; 4]);
    // VMTIR vi3, vf5.z: the low 16 bits.
    ee.exec(s2(0x3C, 0x2, 3, 5));
    assert_eq!(ee.cfc2(3), 3);
}

#[test]
fn fdiv_unit_sets_q_and_flags() {
    let mut ee = Ee::new();
    let f = |x: f32| x.to_bits();
    ee.set_vf(1, [f(1.0), f(4.0), f(9.0), f(-4.0)]);
    // VDIV Q, vf1.x, vf1.z: 1/9 as the console's divider gives it.
    ee.exec(s2(0x38, 0b1000, 1, 1));
    assert_eq!(ee.cfc2(22), 0x3DE3_8E39);
    // VSQRT Q, vf1.y: 2.
    ee.exec(s2(0x39, 0b0100, 1, 0));
    assert_eq!(ee.cfc2(22), f(2.0));
    // VSQRT of -4: 2 with I and SI.
    ee.exec(s2(0x39, 0b1100, 1, 0));
    assert_eq!(ee.cfc2(22), f(2.0));
    assert_eq!(ee.cfc2(16) & 0x410, 0x410);
    // VDIV by zero: +Fmax with D and SD.
    ee.set_vf(2, [f(1.0), 0, 0, 0]);
    ee.exec(s2(0x38, 0b0100, 2, 2));
    assert_eq!(ee.cfc2(22), 0x7FFF_FFFF);
    assert_eq!(ee.cfc2(16) & 0x820, 0x820);
}

#[test]
fn vu_memory_and_callms() {
    let mut ee = Ee::new();
    ee.store_q(5, [1, 2, 3, 4]);
    // VLQI.xyzw vf1, (vi2++) with vi2 = 5.
    ee.set_vi(2, 5);
    ee.exec(s2(0x34, DEST_XYZW, 1, 2));
    assert_eq!(ee.vf(1), [1, 2, 3, 4]);
    assert_eq!(ee.cfc2(2), 6);
    // VSQD.yw vf1, (--vi3) with vi3 = 8: quadword 7.
    ee.set_vi(3, 8);
    ee.exec(s2(0x37, 0x5, 3, 1));
    assert_eq!(ee.cfc2(3), 7);
    assert_eq!(&ee.mem.bytes[0x70..0x80], &w4([0, 2, 0, 4]).to_le_bytes());
    // VISWR.z vi2, (vi3): z of quadword 7 = 6.
    ee.exec(s2(0x3F, 0x2, 2, 3));
    assert_eq!(&ee.mem.bytes[0x78..0x7C], &6u32.to_le_bytes());
    // VCALLMS 0x10: instruction index 0x10.
    ee.exec((0x12 << 26) | (0x10 << 21) | (0x10 << 6) | 0x38);
    let c = ee.rt.calls.last().expect("callms");
    assert_eq!((c.0, c.1[0]), ("r5900_vu_callms", 0x10));
}
