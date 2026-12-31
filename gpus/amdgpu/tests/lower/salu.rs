//! Scalar ALU: SOP2, SOP1, SOPK, SOPC and SOPP, with SCC, EXEC, VCC and
//! the scalar source codes.

use crate::common::*;

const GRID: [u32; 10] = [
    0,
    1,
    2,
    5,
    0x7fff_ffff,
    0x8000_0000,
    0x8000_0001,
    0xffff_fffe,
    0xffff_ffff,
    0x1234_5678,
];

/// Runs `code` from a wave whose SGPRs `init` sets and whose SCC is `scc`.
fn scalar(code: &[Vec<u32>], init: &[(u32, u32)], scc: bool) -> Wave {
    let mut w = Wave::new();
    for &(r, x) in init {
        w.s[r as usize] = x;
    }
    w.scc = scc;
    run(&prog(code), &w)
}

/// `D = S0 op S1` and the SCC the page gives, for one SOP2 opcode.
fn sop2_ref(op: u32, a: u32, b: u32, scc: bool) -> (u32, Option<bool>) {
    let c = u32::from(scc);
    let w = |x: u64| x >= 1 << 32;
    match op {
        0 => (a.wrapping_add(b), Some(w(u64::from(a) + u64::from(b)))),
        1 => (a.wrapping_sub(b), Some(b > a)),
        2 => {
            let d = a.wrapping_add(b);
            (d, Some(a >> 31 == b >> 31 && a >> 31 != d >> 31))
        }
        3 => {
            let d = a.wrapping_sub(b);
            (d, Some(a >> 31 != b >> 31 && a >> 31 != d >> 31))
        }
        4 => (
            a.wrapping_add(b).wrapping_add(c),
            Some(w(u64::from(a) + u64::from(b) + u64::from(c))),
        ),
        5 => (
            a.wrapping_sub(b).wrapping_sub(c),
            Some(u64::from(b) + u64::from(c) > u64::from(a)),
        ),
        6 => ((a as i32).min(b as i32) as u32, Some((a as i32) < b as i32)),
        7 => (a.min(b), Some(a < b)),
        8 => ((a as i32).max(b as i32) as u32, Some(a as i32 > b as i32)),
        9 => (a.max(b), Some(a > b)),
        10 => (if scc { a } else { b }, None),
        14 | 16 | 18 | 20 | 22 | 24 | 26 | 28 => {
            let d = match op {
                14 => a & b,
                16 => a | b,
                18 => a ^ b,
                20 => a & !b,
                22 => a | !b,
                24 => !(a & b),
                26 => !(a | b),
                _ => !(a ^ b),
            };
            (d, Some(d != 0))
        }
        30 => (a << (b & 31), Some(a << (b & 31) != 0)),
        32 => (a >> (b & 31), Some(a >> (b & 31) != 0)),
        34 => {
            let d = ((a as i32) >> (b & 31)) as u32;
            (d, Some(d != 0))
        }
        36 => ((((1u64 << (a & 31)) - 1) as u32) << (b & 31), None),
        38 => (a.wrapping_mul(b), None),
        39 | 40 => {
            let off = b & 31;
            let width = (b >> 16) & 0x7f;
            let d = if op == 39 {
                let m = if width >= 32 {
                    u32::MAX
                } else {
                    (1 << width) - 1
                };
                (a >> off) & m
            } else {
                let s = ((a as i32) >> off) as u32;
                match width {
                    0 => 0,
                    1..=31 => (((s << (32 - width)) as i32) >> (32 - width)) as u32,
                    _ => s,
                }
            };
            (d, Some(d != 0))
        }
        44 => {
            let d = (a as i32).wrapping_sub(b as i32).wrapping_abs() as u32;
            (d, Some(d != 0))
        }
        46..=49 => {
            let n = op - 45;
            let s = (u64::from(a) << n) + u64::from(b);
            (s as u32, Some(w(s)))
        }
        50 => ((b & 0xffff) << 16 | (a & 0xffff), None),
        51 => ((b & 0xffff_0000) | (a & 0xffff), None),
        52 => ((b & 0xffff_0000) | (a >> 16), None),
        53 => (((u64::from(a) * u64::from(b)) >> 32) as u32, None),
        54 => (
            ((i64::from(a as i32) * i64::from(b as i32)) >> 32) as u32,
            None,
        ),
        _ => unreachable!(),
    }
}

/// Every 32-bit SOP2 opcode over a grid of operand pairs, with SCC in
/// and SCC out.
#[test]
fn sop2_b32_grid_against_the_pages() {
    let ops = [
        0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 14, 16, 18, 20, 22, 24, 26, 28, 30, 32, 34, 36, 38, 39,
        40, 44, 46, 47, 48, 49, 50, 51, 52, 53, 54,
    ];
    let mut shifts = GRID.to_vec();
    shifts.extend([
        31,
        32,
        33,
        0x0005_0003,
        0x0020_0004,
        0x0000_001f,
        0x0050_0010,
    ]);
    for (k, &a) in GRID.iter().enumerate() {
        for (j, &b) in shifts.iter().enumerate() {
            let scc_in = (k + j) % 2 == 1;
            let mut code = Vec::new();
            for (n, &op) in ops.iter().enumerate() {
                let d = 10 + 2 * n as u32;
                code.push(sopc(7, 2, int(0)));
                code.push(sop2(op, d, 0, 1));
                code.push(sop2(10, d + 1, int(1), int(0)));
            }
            let w = scalar(&code, &[(0, a), (1, b), (2, u32::from(scc_in))], false);
            for (n, &op) in ops.iter().enumerate() {
                let d = 10 + 2 * n;
                let scc_before = scc_in;
                let (want, scc) = sop2_ref(op, a, b, scc_before);
                assert_eq!(w.s[d], want, "op {op} on {a:#x}, {b:#x}");
                let scc = scc.unwrap_or(scc_before);
                assert_eq!(w.s[d + 1], u32::from(scc), "op {op} SCC on {a:#x}, {b:#x}");
            }
        }
    }
}

/// The manual's functional examples of S_ABSDIFF_I32.
#[test]
fn absdiff_examples() {
    for (a, b, d) in [
        (2u32, 5u32, 3u32),
        (0xffff_ffff, 0, 1),
        (0x8000_0000, 0, 0x8000_0000),
        (0x8000_0000, 1, 0x7fff_ffff),
        (0x8000_0000, 0xffff_ffff, 0x7fff_ffff),
        (0x8000_0000, 0xffff_fffe, 0x7fff_fffe),
    ] {
        let w = scalar(&[sop2(44, 3, 0, 1)], &[(0, a), (1, b)], false);
        assert_eq!(w.s[3], d);
        assert!(w.scc);
    }
}

fn split(x: u64) -> (u32, u32) {
    (x as u32, (x >> 32) as u32)
}

/// The 64-bit SOP2 opcodes on register pairs.
#[test]
fn sop2_b64_pairs() {
    let vals: [u64; 6] = [
        0,
        1,
        0xffff_ffff,
        0x1_0000_0000,
        0x8000_0000_0000_0001,
        0xdead_beef_0123_4567,
    ];
    for &a in &vals {
        for &b in &vals {
            for sh in [0u32, 1, 31, 32, 33, 63, 64, 70] {
                let (a0, a1) = split(a);
                let (b0, b1) = split(b);
                let code = vec![
                    sop2(15, 10, 0, 2),
                    sop2(10, 50, int(1), int(0)),
                    sop2(17, 12, 0, 2),
                    sop2(19, 14, 0, 2),
                    sop2(21, 16, 0, 2),
                    sop2(23, 18, 0, 2),
                    sop2(25, 20, 0, 2),
                    sop2(27, 22, 0, 2),
                    sop2(29, 24, 0, 2),
                    sop2(31, 26, 0, 4),
                    sop2(10, 51, int(1), int(0)),
                    sop2(33, 28, 0, 4),
                    sop2(35, 30, 0, 4),
                    sop2(37, 32, 4, 5),
                    sop2(41, 34, 0, 6),
                    sop2(42, 36, 0, 6),
                    sopc(1, 4, int(0)),
                    sop2(11, 38, 0, 2),
                ];
                let w = scalar(
                    &code,
                    &[
                        (0, a0),
                        (1, a1),
                        (2, b0),
                        (3, b1),
                        (4, sh),
                        (5, sh / 2),
                        (6, sh & 63 | (sh % 70) << 16),
                    ],
                    false,
                );
                let get = |r: usize| u64::from(w.s[r]) | u64::from(w.s[r + 1]) << 32;
                assert_eq!(get(10), a & b);
                assert_eq!(w.s[50], u32::from(a & b != 0));
                assert_eq!(get(12), a | b);
                assert_eq!(get(14), a ^ b);
                assert_eq!(get(16), a & !b);
                assert_eq!(get(18), a | !b);
                assert_eq!(get(20), !(a & b));
                assert_eq!(get(22), !(a | b));
                assert_eq!(get(24), !(a ^ b));
                assert_eq!(get(26), a << (sh & 63));
                assert_eq!(w.s[51], u32::from(a << (sh & 63) != 0));
                assert_eq!(get(28), a >> (sh & 63));
                assert_eq!(get(30), ((a as i64) >> (sh & 63)) as u64);
                let bfm = ((1u128 << (sh & 63)) - 1) as u64;
                assert_eq!(get(32), bfm << ((sh / 2) & 63));
                let off = sh & 63;
                let width = (sh % 70) & 0x7f;
                let m = if width >= 64 {
                    u64::MAX
                } else {
                    (1u64 << width) - 1
                };
                assert_eq!(get(34), (a >> off) & m, "bfe_u64 {a:#x} {off} {width}");
                let s = ((a as i64) >> off) as u64;
                let i = match width {
                    0 => 0,
                    1..=63 => (((s << (64 - width)) as i64) >> (64 - width)) as u64,
                    _ => s,
                };
                assert_eq!(get(36), i, "bfe_i64 {a:#x} {off} {width}");
                assert_eq!(get(38), if sh != 0 { a } else { b });
            }
        }
    }
}

/// `D` and SCC of one 32-bit SOP1 opcode, or `None` where SCC is kept.
fn sop1_ref(op: u32, a: u32) -> (u32, Option<bool>) {
    let nz = |d: u32| (d, Some(d != 0));
    let flbit = |x: u32| if x == 0 { u32::MAX } else { x.leading_zeros() };
    match op {
        3 => (a, None),
        7 => nz(!a),
        9 => nz((0..8).fold(0, |d, q| {
            d | if a >> (4 * q) & 0xf != 0 {
                0xf << (4 * q)
            } else {
                0
            }
        })),
        11 => (a.reverse_bits(), None),
        13 => nz(a.count_zeros()),
        15 => nz(a.count_ones()),
        17 => (
            if a == u32::MAX {
                u32::MAX
            } else {
                a.trailing_ones()
            },
            None,
        ),
        19 => (if a == 0 { u32::MAX } else { a.trailing_zeros() }, None),
        21 => (flbit(a), None),
        23 => {
            let x = if (a as i32) < 0 { !a } else { a };
            (if x == 0 { u32::MAX } else { x.leading_zeros() }, None)
        }
        25 => (a as u8 as i8 as i32 as u32, None),
        26 => (a as u16 as i16 as i32 as u32, None),
        44 => nz((0..8).fold(0, |d, q| d | u32::from(a >> (4 * q) & 0xf != 0) << q)),
        52 => nz((a as i32).wrapping_abs() as u32),
        _ => unreachable!(),
    }
}

/// The 32-bit SOP1 data opcodes over the grid plus the manual's
/// functional examples.
#[test]
fn sop1_b32_against_the_pages() {
    let ops = [3, 7, 9, 11, 13, 15, 17, 19, 21, 23, 25, 26, 44, 52];
    let mut vals = GRID.to_vec();
    vals.extend([
        0xaaaa_aaaa,
        0x5555_5555,
        0xfffe_ffff,
        0x0001_0000,
        0x0000_cccc,
        0xffff_3333,
        0xcccc_cccc,
        0x0000_0080,
        0x0000_8000,
        0x4000_0000,
        0x0000_0f00,
    ]);
    for &a in &vals {
        let mut code = Vec::new();
        for (n, &op) in ops.iter().enumerate() {
            let d = 10 + 2 * n as u32;
            code.push(sopc(1, 1, int(0)));
            code.push(sop1(op, d, 0));
            code.push(sop2(10, d + 1, int(1), int(0)));
        }
        let w = scalar(&code, &[(0, a), (1, 1)], false);
        for (n, &op) in ops.iter().enumerate() {
            let d = 10 + 2 * n;
            let (want, scc) = sop1_ref(op, a);
            assert_eq!(w.s[d], want, "op {op} on {a:#x}");
            assert_eq!(w.s[d + 1], u32::from(scc.unwrap_or(true)), "op {op} SCC");
        }
    }
    let ex = |op: u32, a: u32| scalar(&[sop1(op, 3, 0)], &[(0, a)], false).s[3];
    assert_eq!(ex(13, 0xcccc_cccc), 16);
    assert_eq!(ex(17, 0xfffe_ffff), 16);
    assert_eq!(ex(19, 0x0001_0000), 16);
    assert_eq!(ex(21, 0x7fff_ffff), 1);
    assert_eq!(ex(23, 0xffff_3333), 16);
    assert_eq!(ex(23, 0x8000_0000), 1);
    assert_eq!(ex(52, 0x8000_0000), 0x8000_0000);
    assert_eq!(ex(52, 0x8000_0002), 0x7fff_fffe);
}

/// The 64-bit SOP1 opcodes, the bit set and clear forms and the
/// conditional moves.
#[test]
fn sop1_b64_and_bitset() {
    for &a in &[
        0u64,
        1,
        u64::MAX,
        0x8000_0000_0000_0000,
        0x0000_0001_0000_0000,
        0x0123_4567_89ab_cdef,
        0xffff_ffff_0000_0000,
    ] {
        let (a0, a1) = split(a);
        let code = vec![
            sop1(4, 10, 0),
            sop1(8, 12, 0),
            sop1(10, 14, 0),
            sop1(12, 16, 0),
            sop1(14, 18, 0),
            sop1(16, 19, 0),
            sop1(18, 20, 0),
            sop1(20, 21, 0),
            sop1(22, 22, 0),
            sop1(24, 23, 0),
            sop1(45, 24, 0),
            sop1(59, 26, 0),
            sop1(28, 30, 2),
            sop1(30, 32, 2),
            sop1(27, 34, 2),
            sop1(29, 35, 2),
            sopc(1, int(0), int(0)),
            sop1(6, 36, 0),
            sop1(5, 38, 0),
            sopc(0, int(0), int(0)),
            sop1(6, 40, 0),
            sop1(5, 42, 0),
        ];
        let w = scalar(
            &code,
            &[
                (0, a0),
                (1, a1),
                (2, 37),
                (30, a0),
                (31, a1),
                (32, a0),
                (33, a1),
                (34, a0),
                (35, a0),
            ],
            false,
        );
        let get = |r: usize| u64::from(w.s[r]) | u64::from(w.s[r + 1]) << 32;
        assert_eq!(get(10), a);
        assert_eq!(get(12), !a);
        let wqm = (0..16).fold(0u64, |d, q| {
            d | if a >> (4 * q) & 0xf != 0 {
                0xf << (4 * q)
            } else {
                0
            }
        });
        assert_eq!(get(14), wqm);
        assert_eq!(get(16), a.reverse_bits());
        assert_eq!(w.s[18], a.count_zeros());
        assert_eq!(w.s[19], a.count_ones());
        let neg1 = u32::MAX;
        assert_eq!(
            w.s[20],
            if a == u64::MAX {
                neg1
            } else {
                a.trailing_ones()
            }
        );
        assert_eq!(w.s[21], if a == 0 { neg1 } else { a.trailing_zeros() });
        assert_eq!(w.s[22], if a == 0 { neg1 } else { a.leading_zeros() });
        let x = if (a as i64) < 0 { !a } else { a };
        assert_eq!(w.s[23], if x == 0 { neg1 } else { x.leading_zeros() });
        let qm = (0..16).fold(0u64, |d, q| d | u64::from(a >> (4 * q) & 0xf != 0) << q);
        assert_eq!(get(24), qm);
        let rep = (0..32).fold(0u64, |d, i| d | ((a >> i & 1) * (3 << (2 * i))));
        assert_eq!(get(26), rep);
        assert_eq!(get(30), a & !(1 << 37));
        assert_eq!(get(32), a | 1 << 37);
        assert_eq!(w.s[34], a0 & !(1 << 5));
        assert_eq!(w.s[35], a0 | 1 << 5);
        assert_eq!(get(36), 0);
        assert_eq!(w.s[38], 0);
        assert_eq!(get(40), a);
        assert_eq!(w.s[42], a0);
    }
}

/// How a SAVEEXEC or WREXEC form combines S0 and EXEC.
type ExecOp = fn(u32, u32) -> u32;

/// The wave32 EXEC forms: D gets the old EXEC_LO (SAVEEXEC) or the new
/// one (WREXEC), EXEC_HI is untouched and SCC = EXEC_LO != 0.
#[test]
fn saveexec_and_wrexec_b32() {
    let exec = 0x0f0f_00ffu32;
    for &s in &[0u32, 0xffff_ffff, 0x00ff_ff00, 0x0f0f_00ff] {
        let cases: [(u32, ExecOp, bool); 12] = [
            (60, |s, e| s & e, false),
            (61, |s, e| s | e, false),
            (62, |s, e| s ^ e, false),
            (63, |s, e| s & !e, false),
            (64, |s, e| s | !e, false),
            (65, |s, e| !(s & e), false),
            (66, |s, e| !(s | e), false),
            (67, |s, e| !(s ^ e), false),
            (68, |s, e| !s & e, false),
            (69, |s, e| !s | e, false),
            (70, |s, e| !s & e, true),
            (71, |s, e| s & !e, true),
        ];
        for (op, f, wr) in cases {
            let w = scalar(
                &[sop1(op, 10, 0)],
                &[(0, s), (EXEC_LO, exec), (EXEC_HI, 0x1234)],
                false,
            );
            let new = f(s, exec);
            assert_eq!(w.s[EXEC_LO as usize], new, "op {op}");
            assert_eq!(w.s[EXEC_HI as usize], 0x1234);
            assert_eq!(w.s[10], if wr { new } else { exec }, "op {op}");
            assert_eq!(w.scc, new != 0, "op {op}");
        }
    }
}

/// SOPK: sign extension, the compares, ADDK's signed overflow, MULK and
/// CMOVK.
#[test]
fn sopk_against_the_pages() {
    for &a in &GRID {
        for &k in &[0u16, 1, 5, 0x7fff, 0x8000, 0xfffe, 0xffff] {
            let ks = k as i16 as i32;
            let mut code = vec![
                sopk(0, 10, k),
                sopk(15, 11, k),
                sop2(10, 12, int(1), int(0)),
            ];
            code.push(sopk(16, 13, k));
            for (n, op) in (3..=14).enumerate() {
                code.push(sopk(op, 0, k));
                code.push(sop2(10, 20 + n as u32, int(1), int(0)));
            }
            code.push(sopc(1, int(0), int(0)));
            code.push(sopk(2, 14, k));
            code.push(sopc(0, int(0), int(0)));
            code.push(sopk(2, 15, k));
            let w = scalar(&code, &[(0, a), (11, a), (13, a), (14, a), (15, a)], false);
            assert_eq!(w.s[10], ks as u32);
            let sum = (a as i32).wrapping_add(ks) as u32;
            assert_eq!(w.s[11], sum);
            let ov = a >> 31 == u32::from(k >> 15) && a >> 31 != sum >> 31;
            assert_eq!(w.s[12], u32::from(ov));
            assert_eq!(w.s[13], (a as i32).wrapping_mul(ks) as u32);
            let (ai, ku) = (a as i32, u32::from(k));
            let want = [
                ai == ks,
                ai != ks,
                ai > ks,
                ai >= ks,
                ai < ks,
                ai <= ks,
                a == ku,
                a != ku,
                a > ku,
                a >= ku,
                a < ku,
                a <= ku,
            ];
            for (n, &x) in want.iter().enumerate() {
                assert_eq!(w.s[20 + n], u32::from(x), "cmpk {} {a:#x} {k:#x}", n + 3);
            }
            assert_eq!(w.s[14], a);
            assert_eq!(w.s[15], ks as u32);
        }
    }
}

/// SOPC: every compare, the bit tests and the 64-bit equalities.
#[test]
fn sopc_against_the_pages() {
    for &a in &GRID {
        for &b in &GRID {
            let mut code = Vec::new();
            for op in 0..=15u32 {
                code.push(sopc(op, 0, 1));
                code.push(sop2(10, 10 + op, int(1), int(0)));
            }
            code.push(sopc(18, 0, 2));
            code.push(sop2(10, 30, int(1), int(0)));
            code.push(sopc(19, 0, 2));
            code.push(sop2(10, 31, int(1), int(0)));
            let w = scalar(&code, &[(0, a), (1, b), (2, b), (3, a)], false);
            let (ai, bi) = (a as i32, b as i32);
            let a64 = u64::from(a) | u64::from(b) << 32;
            let b64 = u64::from(b) | u64::from(a) << 32;
            let want = [
                a == b,
                a != b,
                ai > bi,
                ai >= bi,
                ai < bi,
                ai <= bi,
                a == b,
                a != b,
                a > b,
                a >= b,
                a < b,
                a <= b,
                a >> (b & 31) & 1 == 0,
                a >> (b & 31) & 1 == 1,
                a64 >> (b & 63) & 1 == 0,
                a64 >> (b & 63) & 1 == 1,
            ];
            for (op, &x) in want.iter().enumerate() {
                assert_eq!(w.s[10 + op], u32::from(x), "sopc {op} {a:#x} {b:#x}");
            }
            assert_eq!(w.s[30], u32::from(a64 == b64));
            assert_eq!(w.s[31], u32::from(a64 != b64));
        }
    }
}

/// Scalar source codes: inline integers and floats, literals (zero- or
/// sign-extended to 64 bits as the operand's type says), VCCZ, EXECZ,
/// SCC, M0 and NULL.
#[test]
fn scalar_sources() {
    let code = vec![
        sop1(3, 0, int(-16)),
        sop1(3, 1, int(64)),
        sop1(3, 2, 240),
        sop1(3, 3, 248),
        vec![0xbe84_03ff, 0xdead_beef],
        sop1(4, 6, int(-1)),
        sop1(4, 8, 242),
        vec![0xbe8a_04ff, 0x8000_0000],
        [sop2(35, 12, LIT, int(1)), vec![0x8000_0000]].concat(),
        sop1(3, 14, VCCZ),
        sop1(3, 15, EXECZ),
        sopc(0, int(0), int(0)),
        sop1(3, 16, SCC),
        sop1(3, 17, M0),
        sop1(3, NULL, int(7)),
        sop1(3, 18, NULL),
        sop1(3, M0, int(9)),
    ];
    let w = scalar(
        &code,
        &[(VCC_LO, 0), (VCC_HI, 1), (M0, 0x77), (12, 1), (13, 0)],
        false,
    );
    assert_eq!(w.s[0], (-16i32) as u32);
    assert_eq!(w.s[1], 64);
    assert_eq!(w.s[2], 0x3f00_0000);
    assert_eq!(w.s[3], 0x3e22_f983);
    assert_eq!(w.s[4], 0xdead_beef);
    assert_eq!((w.s[6], w.s[7]), (u32::MAX, u32::MAX));
    assert_eq!((w.s[8], w.s[9]), (0, 0x3ff0_0000));
    assert_eq!((w.s[10], w.s[11]), (0x8000_0000, 0));
    assert_eq!((w.s[12], w.s[13]), (0xc000_0000, u32::MAX));
    assert_eq!(w.s[14], 1, "VCCZ looks at VCC_LO only in wave32");
    assert_eq!(w.s[15], 0);
    assert_eq!(w.s[16], 1);
    assert_eq!(w.s[17], 0x77);
    assert_eq!(w.s[18], 0);
    assert_eq!(w.s[M0 as usize], 9);
    assert_eq!(dis(&code[7]), "s_mov_b64 s[10:11], 0x80000000");
}

/// A counted loop on S_CBRANCH_SCC1, a forward S_BRANCH over an
/// instruction, and each conditional branch taken and not taken.
#[test]
fn branches() {
    let code = vec![
        sop1(3, 0, int(0)),
        sop1(3, 1, int(5)),
        sop2(0, 0, 0, int(3)),
        sop2(1, 1, 1, int(1)),
        sopc(7, 1, int(0)),
        sopp(5, -4),
        sopp(2, 1),
        sop1(3, 2, int(1)),
        sop1(3, 3, int(2)),
    ];
    let w = scalar(&code, &[], false);
    assert_eq!(w.s[0], 15);
    assert_eq!(w.s[1], 0);
    assert_eq!(w.s[2], 0);
    assert_eq!(w.s[3], 2);
    for (op, init, taken) in [
        (4u32, [(VCC_LO, 0), (EXEC_LO, 1)], false),
        (4, [(VCC_LO, 0), (EXEC_LO, 1)], false),
        (5, [(VCC_LO, 0), (EXEC_LO, 1)], true),
        (6, [(VCC_LO, 0), (EXEC_LO, 1)], true),
        (6, [(VCC_LO, 4), (EXEC_LO, 1)], false),
        (7, [(VCC_LO, 4), (EXEC_LO, 1)], true),
        (7, [(VCC_LO, 0), (VCC_HI, 1)], false),
        (8, [(VCC_LO, 0), (EXEC_LO, 0)], true),
        (8, [(VCC_LO, 0), (EXEC_LO, 2)], false),
        (9, [(VCC_LO, 0), (EXEC_LO, 2)], true),
        (9, [(EXEC_LO, 0), (EXEC_HI, 3)], false),
    ] {
        let code = vec![sopp(op, 1), sop1(3, 20, int(1)), sop1(3, 21, int(2))];
        let w = scalar(&code, &init, true);
        assert_eq!(w.s[20], u32::from(!taken), "branch {op} {init:?}");
        assert_eq!(w.s[21], 2);
    }
}

/// S_ENDPGM ends the program before what follows; running past the last
/// instruction ends it with a fault bit; waits and hints change nothing.
#[test]
fn end_and_no_ops() {
    let w = scalar(
        &[
            sopp(0, 3),
            sopp(12, 0),
            sopk(1, 0, 3),
            sopk(23, NULL, 0),
            sopp(33, 2),
            sop1(3, 0, int(1)),
            endpgm(),
            sop1(3, 0, int(2)),
        ],
        &[],
        false,
    );
    assert_eq!(w.s[0], 1);
    assert_eq!(w.fault, 0);
    let mut start = Wave::new();
    start.s[1] = 3;
    let w = run(&sop1(3, 0, 1), &start);
    assert_eq!(w.s[0], 3);
    assert_eq!(w.fault, relift_gpu_amdgpu::lower::fault::RAN_OFF);
}

#[test]
fn checked_vote_scc_matches_both_halves() {
    for (op, and_not) in [(15, false), (21, true)] {
        for vcc in [0u64, u64::MAX, 1, 1 << 63, !(1 << 63)] {
            let value = if and_not { !vcc } else { vcc };
            let wave = scalar(
                &[sop2(op, 6, EXEC_LO, VCC_LO)],
                &[
                    (EXEC_LO, u32::MAX),
                    (EXEC_HI, u32::MAX),
                    (VCC_LO, vcc as u32),
                    (VCC_HI, (vcc >> 32) as u32),
                ],
                value == 0,
            );
            assert_eq!(wave.fault, 0);
            assert_eq!((wave.s[6], wave.s[7]), split(value));
            assert_eq!(wave.scc, value != 0);
            if vcc != 0 && vcc != u64::MAX {
                let absent = value.trailing_ones();
                assert_ne!(wave.scc, value & (1 << absent) != 0);
            }
        }
    }
}
