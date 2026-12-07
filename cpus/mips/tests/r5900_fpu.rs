//! The R5900 FPU (COP1) against a console: every line of ps2autotests'
//! `cpu/ee_fpu` results (`tests/data/ps2autotests`) is replayed here.
//!
//! Each test program sets its operands, runs one FPU instruction and prints
//! the results. This test runs the same instruction sequences (the test
//! macros of the ps2autotests sources: `lui`/`ori`/`mtc1` for an operand,
//! `adda.s` with -0 to set ACC, `madd.s` with -0 and +0 to read it,
//! `cfc1` for the condition bit, the `dsll32`/`or`/`pcpyld` setups of the
//! transfer tests) through the lifted templates on the IR interpreter, one
//! instruction at a time on one machine state, and compares every value
//! the console printed. `lwc1`/`swc1` and the `bc1x` branches are not run:
//! the R5900's `ldst` and `branch` classes have no templates yet.
//!
//! `cargo test -p relift-cpu-mips --test r5900_fpu -- --nocapture` prints
//! the pass count of every group.

use relift_cpu_mips::r5900::lift;
use relift_cpu_mips::r5900::regs;
use relift_ir::Flow;
use relift_ir::interp::{self, Error, FlatMemory, Intrinsics, State};

const PC: u32 = 0x0010_0000;

const ARITHMETIC: &str = include_str!("data/ps2autotests/ee_fpu/arithmetic.expected");
const MULDIV: &str = include_str!("data/ps2autotests/ee_fpu/muldiv.expected");
const SQRT: &str = include_str!("data/ps2autotests/ee_fpu/sqrt.expected");
const COMPARE: &str = include_str!("data/ps2autotests/ee_fpu/compare.expected");
const CONVERT: &str = include_str!("data/ps2autotests/ee_fpu/convert.expected");
const FCR: &str = include_str!("data/ps2autotests/ee_fpu/fcr.expected");
const TRANSFER: &str = include_str!("data/ps2autotests/ee_fpu/transfer.expected");

struct NoIntrinsics;

impl Intrinsics for NoIntrinsics {
    fn call(&mut self, name: &'static str, _a: &[u128]) -> Result<u128, Error> {
        Err(Error::UnknownIntrinsic(name))
    }
}

// ---- encodings

const T6: u32 = 14;
const R3: u32 = 3;

fn cop1(rs: u32, rt: u32, fs: u32, low: u32) -> u32 {
    (0x11 << 26) | (rs << 21) | (rt << 16) | (fs << 11) | low
}
/// A format S operation `funct` with `fd`, `fs` and `ft`.
fn fop(funct: u32, fd: u32, fs: u32, ft: u32) -> u32 {
    cop1(0x10, ft, fs, (fd << 6) | funct)
}
fn mfc1(rt: u32, fs: u32) -> u32 {
    cop1(0, rt, fs, 0)
}
fn cfc1(rt: u32, fs: u32) -> u32 {
    cop1(2, rt, fs, 0)
}
fn mtc1(rt: u32, fs: u32) -> u32 {
    cop1(4, rt, fs, 0)
}
fn ctc1(rt: u32, fs: u32) -> u32 {
    cop1(6, rt, fs, 0)
}
fn lui(rt: u32, imm: u32) -> u32 {
    (0x0F << 26) | (rt << 16) | (imm & 0xFFFF)
}
fn ori(rt: u32, rs: u32, imm: u32) -> u32 {
    (0x0D << 26) | (rs << 21) | (rt << 16) | (imm & 0xFFFF)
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

const ADD: u32 = 0x00;
const SUB: u32 = 0x01;
const MUL: u32 = 0x02;
const DIV: u32 = 0x03;
const SQRT_S: u32 = 0x04;
const ABS: u32 = 0x05;
const MOV: u32 = 0x06;
const NEG: u32 = 0x07;
const RSQRT: u32 = 0x16;
const ADDA: u32 = 0x18;
const SUBA: u32 = 0x19;
const MULA: u32 = 0x1A;
const MADD: u32 = 0x1C;
const MSUB: u32 = 0x1D;
const MADDA: u32 = 0x1E;
const MSUBA: u32 = 0x1F;
const CVT_W: u32 = 0x24;
const MAX: u32 = 0x28;
const MIN: u32 = 0x29;
const C_F: u32 = 0x30;
const C_EQ: u32 = 0x32;
const C_LT: u32 = 0x34;
const C_LE: u32 = 0x36;

/// The machine: one interpreter state that every lifted instruction runs
/// on in turn.
struct Ee {
    st: State,
}

impl Ee {
    /// After reset: COP1 usable, FCR31 at its reset value.
    fn new() -> Ee {
        let mut st = State::new(regs::regs().len());
        st.regs[regs::STATUS.index()] = 1 << 29;
        st.regs[regs::FCR31.index()] = 0x0100_0001;
        Ee { st }
    }

    fn exec(&mut self, word: u32) {
        let l = lift::lift(PC, word, 0).unwrap_or_else(|e| panic!("{word:#010x}: {e}"));
        l.block.verify().expect("verifies");
        let mut mem = FlatMemory {
            base: 0,
            bytes: Vec::new(),
        };
        let out = interp::run(&l.block, &mut self.st, &mut mem, &mut NoIntrinsics).expect("runs");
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

    /// `lui $t6; ori $t6; mtc1 $t6, $f<n>` (the tests' `SET_U32`).
    fn set_f(&mut self, n: u32, v: u32) {
        self.exec(lui(T6, v >> 16));
        self.exec(ori(T6, T6, v));
        self.exec(mtc1(T6, n));
    }

    /// `mfc1` of `$f<n>`: the raw bits, as `swc1` stores them.
    fn f(&mut self, n: u32) -> u32 {
        self.exec(mfc1(R3, n));
        self.gpr(R3) as u32
    }

    /// The condition bit, through `cfc1 $31`.
    fn c(&mut self) -> bool {
        self.exec(cfc1(R3, 31));
        self.gpr(R3) >> 23 & 1 != 0
    }

    /// `SET_ACC`: ACC = `$f4` + -0 by `adda.s`.
    fn set_acc(&mut self, v: u32) {
        self.set_f(4, v);
        self.set_f(5, 0x8000_0000);
        self.exec(fop(ADDA, 0, 4, 5));
    }

    /// `PRINT_ACC`: `madd.s $f4, -0, +0`, then `$f4`.
    fn acc(&mut self) -> u32 {
        self.set_f(6, 0x8000_0000);
        self.set_f(7, 0);
        self.exec(fop(MADD, 4, 6, 7));
        self.f(4)
    }
}

// ---- the result files

/// ps2autotests' named operands (`shared.h`).
fn named(s: &str) -> Option<u32> {
    Some(match s {
        "CF_ZERO" => 0,
        "CF_NEGZERO" => 0x8000_0000,
        "CF_MAX" => 0x7FFF_FFFF,
        "CF_MIN" => 0xFFFF_FFFF,
        "CF_MAX_MANTISSA" => 0x3FFF_FFFF,
        "CF_MAX_EXP" => 0x7F80_0001,
        "CF_MIN_EXP" => 0x0000_0001,
        "CF_NEGONE" => 0xBF80_0000,
        "CF_ONE" => 0x3F80_0000,
        "CF_GARBAGE1" => 0x0000_1337,
        "CF_GARBAGE2" => 0xDEAD_BEEF,
        _ => return None,
    })
}

/// An operand as printed: a name or `xxxxxxxx/<float>`.
fn operand(s: &str) -> u32 {
    let s = s.trim();
    named(s).unwrap_or_else(|| {
        u32::from_str_radix(&s[..8], 16).unwrap_or_else(|_| panic!("operand {s:?}"))
    })
}

/// Every `xxxxxxxx/` value in `s`.
fn values(s: &str) -> Vec<u32> {
    s.split_whitespace()
        .filter_map(|t| {
            let t = t.trim_start_matches('(');
            (t.len() > 9 && t.as_bytes()[8] == b'/')
                .then(|| u32::from_str_radix(&t[..8], 16).expect("hex"))
        })
        .collect()
}

/// One printed case: its group, the accumulator operand (the `(a)` of the
/// multiply-add groups), the operands and what the console printed after
/// the colon.
struct Case<'a> {
    group: &'a str,
    line: &'a str,
    acc: Option<u32>,
    ops: Vec<u32>,
    out: &'a str,
}

fn cases(text: &str) -> Vec<Case<'_>> {
    let mut group = "";
    let mut v = Vec::new();
    for line in text.lines() {
        if let Some(g) = line.strip_suffix(':')
            && !g.starts_with(' ')
            && !g.contains(' ')
        {
            group = g;
            continue;
        }
        let Some(body) = line.strip_prefix("  ") else {
            continue;
        };
        let body = body.strip_prefix(group).expect("case of its group").trim();
        let (lhs, out) = body.split_once(": ").expect("a colon");
        let (acc, lhs) = match lhs.strip_prefix('(') {
            Some(r) => {
                let (a, rest) = r.split_once(')').expect("(acc)");
                (Some(operand(a)), rest.trim())
            }
            None => (None, lhs),
        };
        let ops = lhs.split(", ").map(operand).collect();
        v.push(Case {
            group,
            line,
            acc,
            ops,
            out,
        });
    }
    v
}

/// Runs a case the way its test program does; gives the printed values
/// (or the condition) to compare.
fn run(c: &Case<'_>) -> Result<(Vec<u32>, Option<bool>), String> {
    let mut ee = Ee::new();
    let (fd, fs, ft) = (0, 1, 2);
    let two = |ee: &mut Ee, funct| {
        ee.set_f(fd, 0x1337);
        ee.set_f(fs, c.ops[0]);
        ee.set_f(ft, c.ops[1]);
        ee.exec(fop(funct, fd, fs, ft));
        vec![ee.f(fd)]
    };
    let one = |ee: &mut Ee, funct, field_t: bool| {
        ee.set_f(fd, 0x1337);
        let r = if field_t { ft } else { fs };
        ee.set_f(r, c.ops[0]);
        let w = if funct == 0x20 {
            cop1(0x14, 0, fs, (fd << 6) | 0x20)
        } else if field_t {
            fop(funct, fd, 0, ft)
        } else {
            fop(funct, fd, fs, 0)
        };
        ee.exec(w);
        vec![ee.f(fd)]
    };
    let to_acc = |ee: &mut Ee, funct| {
        ee.set_acc(c.acc.unwrap_or(0x1337));
        ee.set_f(fs, c.ops[0]);
        ee.set_f(ft, c.ops[1]);
        ee.exec(fop(funct, 0, fs, ft));
        vec![ee.acc()]
    };
    let compare = |ee: &mut Ee, funct| {
        ee.set_f(fs, c.ops[0]);
        ee.set_f(ft, c.ops[1]);
        ee.exec(fop(funct, 0, fs, ft));
        ee.c()
    };
    let got = match c.group {
        "add" => two(&mut ee, ADD),
        "sub" => two(&mut ee, SUB),
        "mul" => two(&mut ee, MUL),
        "div" => two(&mut ee, DIV),
        "max" => two(&mut ee, MAX),
        "min" => two(&mut ee, MIN),
        "rsqrt" => two(&mut ee, RSQRT),
        "abs" => one(&mut ee, ABS, false),
        "mov" => one(&mut ee, MOV, false),
        "neg" => one(&mut ee, NEG, false),
        "sqrt" => one(&mut ee, SQRT_S, true),
        "cvt.w.s" => one(&mut ee, CVT_W, false),
        "cvt.s.w" => one(&mut ee, 0x20, false),
        "adda" => to_acc(&mut ee, ADDA),
        "suba" => to_acc(&mut ee, SUBA),
        "mula" => to_acc(&mut ee, MULA),
        "madda" => to_acc(&mut ee, MADDA),
        "msuba" => to_acc(&mut ee, MSUBA),
        "madd" | "msub" => {
            ee.set_f(fd, 0x1337);
            ee.set_acc(c.acc.expect("(acc)"));
            ee.set_f(fs, c.ops[0]);
            ee.set_f(ft, c.ops[1]);
            let f = if c.group == "madd" { MADD } else { MSUB };
            ee.exec(fop(f, fd, fs, ft));
            let d = ee.f(fd);
            vec![d, ee.acc()]
        }
        "eq" => return Ok((vec![], Some(compare(&mut ee, C_EQ)))),
        "f" => return Ok((vec![], Some(compare(&mut ee, C_F)))),
        "lt" => return Ok((vec![], Some(compare(&mut ee, C_LT)))),
        "le" => return Ok((vec![], Some(compare(&mut ee, C_LE)))),
        g => return Err(format!("no sequence for group {g}")),
    };
    Ok((got, None))
}

/// Pass and fail counts per group, in file order.
type Table = Vec<(String, usize, usize)>;

fn count(t: &mut Table, group: &str, ok: bool) {
    if t.last().is_none_or(|r| r.0 != group) {
        t.push((group.to_string(), 0, 0));
    }
    let r = t.last_mut().expect("row");
    if ok {
        r.1 += 1;
    } else {
        r.2 += 1;
    }
}

fn check_file(name: &str, text: &str, t: &mut Table, fails: &mut Vec<String>) {
    for c in cases(text) {
        let (got, cond) = run(&c).unwrap_or_else(|e| panic!("{name}: {e}"));
        let ok = match cond {
            Some(b) => c.out == if b { "true" } else { "false" },
            None => values(c.out) == got,
        };
        count(t, &format!("{name}/{}", c.group), ok);
        if !ok {
            let got: Vec<String> = got.iter().map(|v| format!("{v:08x}")).collect();
            fails.push(format!("{}  -> {} {cond:?}", c.line.trim(), got.join(" ")));
        }
    }
}

fn print(t: &Table) {
    println!("| ps2autotests ee_fpu group | pass | fail |");
    println!("|---|---|---|");
    for (g, p, f) in t {
        println!("| {g} | {p} | {f} |");
    }
}

#[test]
fn arithmetic_matches_the_console() {
    let mut t = Table::new();
    let mut fails = Vec::new();
    check_file("arithmetic", ARITHMETIC, &mut t, &mut fails);
    check_file("muldiv", MULDIV, &mut t, &mut fails);
    check_file("sqrt", SQRT, &mut t, &mut fails);
    check_file("compare", COMPARE, &mut t, &mut fails);
    check_file("convert", CONVERT, &mut t, &mut fails);
    print(&t);
    let n: usize = t.iter().map(|r| r.1 + r.2).sum();
    assert!(n > 900, "{n} cases read");
    assert!(
        fails.is_empty(),
        "{} differ:\n{}",
        fails.len(),
        fails.join("\n")
    );
}

/// The `printfcrs` lines of `fcr`: FCR0 to FCR31 (`all`) or FCR0 and
/// FCR31, read with `cfc1`.
fn fcrs(ee: &mut Ee, title: &str, all: bool) -> String {
    let mut r = |n: u32| {
        ee.exec(cfc1(R3, n));
        ee.gpr(R3) as u32
    };
    let mut s = format!("{title}:\n  ");
    if all {
        for i in 0..31 {
            s += &format!("fcr{i}: {:08x}, ", r(i));
        }
    } else {
        s += &format!("fcr0: {:08x}, ", r(0));
    }
    s += &format!("fcr31: {:08x}\n", r(31));
    s
}

/// `printf("%f")` of a result, as the console's printf gives the values
/// that occur here.
fn printf_f(v: u32) -> String {
    if v >> 23 & 0xFF == 0xFF {
        "NaN".into()
    } else {
        format!("{:.6}", f64::from(f32::from_bits(v)))
    }
}

#[test]
fn control_registers_and_flags_match_the_console() {
    let mut ee = Ee::new();
    let mut out = String::from("-- TEST BEGIN\n");
    fn update(ee: &mut Ee, v: u32) {
        ee.set_gpr(2, u128::from(v));
        ee.exec(ctc1(2, 31));
    }
    out += &fcrs(&mut ee, "Initial", true);
    ee.set_gpr(2, 0xDEAD_BEEF);
    ee.exec(ctc1(2, 0));
    out += &fcrs(&mut ee, "Update fcr0", false);
    for (v, title) in [
        (0x0000_0003, "Update rounding mode (RM)"),
        (0x0000_007C, "Update flags"),
    ] {
        update(&mut ee, v);
        out += &fcrs(&mut ee, title, false);
    }
    out += &fcrs(&mut ee, "All regs", true);
    for (v, title) in [
        (0x0000_0F80, "Update enables"),
        (0x0001_F000, "Update cause"),
        (0x0002_0000, "Update unimplemented (E)"),
        (0x0100_0000, "Update flushing (FS)"),
        (0x0040_0000, "Update flushing (FO)"),
        (0x0020_0000, "Update flushing (FN)"),
        (0x0080_0000, "Update FCC"),
        (0xFE00_0000, "Update FCC1-7"),
        (0x001C_0000, "Update unknown"),
    ] {
        update(&mut ee, v);
        out += &fcrs(&mut ee, title, false);
    }
    out += "\nFlag situations:\n";
    // (title, operand writes, the operation): $f0 is the result.
    type Situation = (&'static str, &'static [(u32, u32)], u32);
    let situations: [Situation; 7] = [
        ("sqrt(-1)", &[(0, 0xBF80_0000)], fop(SQRT_S, 0, 0, 0)),
        ("Divide zero by zero", &[(0, 0)], fop(DIV, 0, 0, 0)),
        (
            "Divide one by zero",
            &[(1, 0x3F80_0000), (0, 0)],
            fop(DIV, 0, 1, 0),
        ),
        ("NAN math", &[(0, 0x7F80_0001)], fop(ADD, 0, 0, 0)),
        ("Overflow", &[(0, 0x7F7F_FFFF)], fop(MUL, 0, 0, 0)),
        (
            "Underflow",
            &[(1, 0x0080_0000), (0, 0x4040_0000)],
            fop(DIV, 0, 1, 0),
        ),
        (
            "Inexact",
            &[(1, 0x3F80_0000), (0, 0x4040_FFFF)],
            fop(DIV, 0, 1, 0),
        ),
    ];
    for (title, sets, op) in situations {
        update(&mut ee, 0);
        for &(r, v) in sets {
            ee.set_f(r, v);
        }
        ee.exec(op);
        let res = ee.f(0);
        out += &fcrs(&mut ee, title, false);
        out += &format!("  result = {}\n", printf_f(res));
    }
    out += "-- TEST END\n";
    println!("fcr: {} lines", out.lines().count());
    assert_eq!(out, FCR);
}

#[test]
fn transfers_match_the_console() {
    // The four 32-bit words of a register, word 3 first (`PRINT_R`).
    fn words(v: u128) -> String {
        (0..4)
            .rev()
            .map(|i| format!("{:08x}", (v >> (32 * i)) as u32))
            .collect::<Vec<_>>()
            .join(" ")
    }
    // `PRINT_F` of a value under 0.005 in magnitude.
    fn tiny(v: u32) -> String {
        assert!(f32::from_bits(v & 0x7FFF_FFFF) < 0.005);
        format!("{v:08x}/{}0.00", if v >> 31 != 0 { '-' } else { '+' })
    }
    // `dsll32 $t6, r, 0; or $t6, $t6, r; pcpyld r, $t6, $t6`
    fn spread(ee: &mut Ee, r: u32, v: u32) {
        ee.set_gpr(r, u128::from(v));
        ee.exec(dsll32(T6, r, 0));
        ee.exec(or(T6, T6, r));
        ee.exec(pcpyld(r, T6, T6));
    }
    let mut ee = Ee::new();
    let mut lines = Vec::new();

    spread(&mut ee, 2, 0x1234_5678);
    ee.exec(cfc1(2, 31));
    lines.push(format!("cfc1: {}", words(ee.gpr(2))));
    ee.exec(cfc1(0, 31));
    ee.exec(por(2, 0, 0));
    lines.push(format!("cfc1 -> $0: {}", words(ee.gpr(2))));

    spread(&mut ee, 2, 0xFFFF_FFFF);
    ee.exec(ctc1(2, 31));
    ee.exec(cfc1(2, 31));
    lines.push(format!("ctc1: {}", words(ee.gpr(2))));

    for (f, r, what) in [
        (0xBF80_0000, 0x80F0_000F, "negative"),
        (0x3F80_0000, 0x00F0_000F, "positive"),
    ] {
        ee.set_f(1, f);
        spread(&mut ee, 2, r);
        ee.exec(mfc1(2, 1));
        lines.push(format!("mfc1 {what}: {}", words(ee.gpr(2))));
    }
    ee.exec(mfc1(0, 1));
    ee.exec(por(2, 0, 0));
    lines.push(format!("mfc1 -> $0: {}", words(ee.gpr(2))));

    ee.set_f(1, 0x3F80_0000);
    spread(&mut ee, 2, 0x80F0_000F);
    ee.exec(mtc1(2, 1));
    lines.push(format!("mtc1 negative: {}", tiny(ee.f(1))));
    ee.set_f(1, 0x3F80_0000);
    ee.exec(lui(T6, 0xFFFF));
    ee.exec(ori(T6, T6, 0xFFFF));
    ee.exec(dsll32(T6, T6, 0));
    ee.set_gpr(2, 0x00F0_000F);
    ee.exec(or(T6, T6, 2));
    ee.exec(pcpyld(2, T6, T6));
    ee.exec(mtc1(2, 1));
    lines.push(format!("mtc1 positive: {}", tiny(ee.f(1))));

    let want: Vec<&str> = TRANSFER
        .lines()
        .filter(|l| l.starts_with("cfc1") || l.starts_with("ctc1") || l.starts_with("m"))
        .collect();
    println!(
        "transfer: {} of {} lines run",
        lines.len(),
        TRANSFER.lines().count()
    );
    assert_eq!(lines, want);
}
