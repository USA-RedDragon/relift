//! Discovery on synthetic ROMs assembled here. The body of a synthetic
//! image is a counting pattern, so any instruction found outside the
//! assembled code is false code.

use std::collections::BTreeSet;

use relift_gba_analyze::{
    CopyKind, EdgeKind, Limit, Loc, Origin, Report, UnresolvedKind, analyze, analyze_multiboot,
    analyze_with,
};
use relift_gba_formats::synth::{self, Spec};

const BASE: u32 = 0x0800_0000;

struct Asm {
    rom: Vec<u8>,
}

impl Asm {
    fn new() -> Asm {
        Asm {
            rom: synth::rom(&Spec {
                len: 0x1000,
                ..Spec::default()
            }),
        }
    }

    fn w32(&mut self, addr: u32, v: u32) {
        let o = (addr - BASE) as usize;
        self.rom[o..o + 4].copy_from_slice(&v.to_le_bytes());
    }

    fn w16(&mut self, addr: u32, v: u16) {
        let o = (addr - BASE) as usize;
        self.rom[o..o + 2].copy_from_slice(&v.to_le_bytes());
    }

    fn arm(&mut self, addr: u32, words: &[u32]) {
        for (i, w) in words.iter().enumerate() {
            self.w32(addr + 4 * i as u32, *w);
        }
    }

    fn thumb(&mut self, addr: u32, halves: &[u16]) {
        for (i, h) in halves.iter().enumerate() {
            self.w16(addr + 2 * i as u32, *h);
        }
    }

    fn entry_to(&mut self, target: u32) {
        self.w32(BASE, a_b(BASE, target));
        synth::fix_complement(&mut self.rom);
    }

    fn run(mut self, entry: u32) -> Report {
        self.entry_to(entry);
        analyze(&self.rom).expect("synthetic image analyzes")
    }
}

fn a_ldr_lit(rd: u32, at: u32, pool: u32) -> u32 {
    0xE59F_0000 | rd << 12 | (pool - (at + 8))
}

fn a_bx(rm: u32) -> u32 {
    0xE12F_FF10 | rm
}

fn a_b(at: u32, to: u32) -> u32 {
    0xEA00_0000 | (to.wrapping_sub(at + 8) >> 2 & 0x00FF_FFFF)
}

fn a_str(rd: u32, rn: u32) -> u32 {
    0xE580_0000 | rn << 16 | rd << 12
}

fn a_swi(n: u32) -> u32 {
    0xEF00_0000 | n << 16
}

const A_MOV_LR_PC: u32 = 0xE1A0_E00F;
const A_BX_LR: u32 = 0xE12F_FF1E;
const A_MOV_R0_1: u32 = 0xE3A0_0001;

fn t_ldr_lit(rd: u16, at: u32, pool: u32) -> u16 {
    let pc = (at + 4) & !3;
    0x4800 | rd << 8 | ((pool - pc) / 4) as u16
}

fn t_bl(at: u32, to: u32) -> [u16; 2] {
    let off = to.wrapping_sub(at + 4);
    [
        0xF000 | (off >> 12 & 0x7FF) as u16,
        0xF800 | (off >> 1 & 0x7FF) as u16,
    ]
}

fn t_b(at: u32, to: u32) -> u16 {
    0xE000 | (to.wrapping_sub(at + 4) >> 1 & 0x7FF) as u16
}

fn t_bhi(at: u32, to: u32) -> u16 {
    0xD800 | (to.wrapping_sub(at + 4) >> 1 & 0xFF) as u16
}

fn t_bx(rm: u16) -> u16 {
    0x4700 | rm << 3
}

fn t_mov_pc(rm: u16) -> u16 {
    0x4687 | rm << 3
}

const T_PUSH_LR: u16 = 0xB500;
const T_POP_R0: u16 = 0xBC01;
const T_BX_LR: u16 = 0x4770;
const T_MOVS_R0_1: u16 = 0x2001;
const T_CMP_R0_2: u16 = 0x2802;
const T_LSLS_R0_R0_2: u16 = 0x0080;
const T_ADDS_R0_R0_R1: u16 = 0x1840;
const T_LDR_R0_R0: u16 = 0x6800;
const T_STR_R0_R4: u16 = 0x6020;

fn insts(r: &Report) -> BTreeSet<(u32, bool)> {
    r.instructions().keys().map(|l| (l.addr, l.thumb)).collect()
}

fn arm(addrs: &[u32]) -> Vec<(u32, bool)> {
    addrs.iter().map(|a| (*a, false)).collect()
}

fn thumb(addrs: &[u32]) -> Vec<(u32, bool)> {
    addrs.iter().map(|a| (*a, true)).collect()
}

fn set(parts: &[Vec<(u32, bool)>]) -> BTreeSet<(u32, bool)> {
    parts.iter().flatten().copied().collect()
}

#[test]
fn bx_interworks_and_thumb_bl_pairs_call() {
    let mut a = Asm::new();
    let e = 0x0800_0100;
    a.arm(
        e,
        &[a_ldr_lit(0, e, e + 0xC), a_bx(0), 0xE7FF_DEFE, 0x0800_0201],
    );
    let t = 0x0800_0200;
    let bl = t_bl(t + 2, 0x0800_0240);
    a.thumb(t, &[T_PUSH_LR, bl[0], bl[1], T_POP_R0, t_bx(0)]);
    a.thumb(0x0800_0240, &[T_MOVS_R0_1, T_BX_LR]);
    let r = a.run(e);
    assert_eq!(
        insts(&r),
        set(&[
            arm(&[BASE, e, e + 4]),
            thumb(&[t, t + 2, t + 4, t + 6, t + 8, 0x0800_0240, 0x0800_0242]),
        ])
    );
    assert!(r.data.contains(&(e + 0xC, 4)));
    let callee = r
        .functions
        .get(&Loc::rom(0x0800_0240, true))
        .expect("callee");
    assert_eq!(callee.origin, Origin::Called);
    assert!(callee.returns);
    assert!(r.unresolved.is_empty(), "{:?}", r.unresolved);
}

#[test]
fn literal_pools_are_data_not_code() {
    let mut a = Asm::new();
    let t = 0x0800_0200;
    a.arm(
        0x0800_0100,
        &[a_ldr_lit(0, 0x0800_0100, 0x0800_0108), a_bx(0), t | 1],
    );
    a.thumb(
        t,
        &[
            t_ldr_lit(1, t, t + 8),
            t_b(t + 2, t + 0xC),
            0xBEEF,
            0xBEEF,
            0x1234,
            0x5678,
            T_BX_LR,
        ],
    );
    let r = a.run(0x0800_0100);
    let found = insts(&r);
    assert!(found.contains(&(t + 0xC, true)));
    for at in [t + 4, t + 6, t + 8, t + 0xA] {
        assert!(!found.contains(&(at, true)), "{at:#x} decoded");
    }
    assert!(r.data.contains(&(t + 8, 4)));
    assert!(r.conflicts.is_empty());
}

#[test]
fn bounded_thumb_jump_table_resolves_every_case() {
    let mut a = Asm::new();
    let t = 0x0800_0200;
    a.arm(
        0x0800_0100,
        &[a_ldr_lit(1, 0x0800_0100, 0x0800_0108), a_bx(1), t | 1],
    );
    let table = 0x0800_0220;
    let cases = [0x0800_0240, 0x0800_0244, 0x0800_0248];
    a.thumb(
        t,
        &[
            T_CMP_R0_2,
            t_bhi(t + 2, t + 0x10),
            T_LSLS_R0_R0_2,
            t_ldr_lit(1, t + 6, t + 0x1C),
            T_ADDS_R0_R0_R1,
            T_LDR_R0_R0,
            t_mov_pc(0),
            0,
            T_BX_LR,
        ],
    );
    a.w32(t + 0x1C, table);
    for (i, c) in cases.iter().enumerate() {
        a.w32(table + 4 * i as u32, *c);
        a.thumb(*c, &[T_MOVS_R0_1, T_BX_LR]);
    }
    a.w32(table + 12, 0x0800_0301);
    let r = a.run(0x0800_0100);
    let f = r.functions.get(&Loc::rom(t, true)).expect("switch");
    assert_eq!(f.tables.len(), 1);
    assert_eq!(f.tables[0].max, 2);
    assert_eq!(
        f.tables[0]
            .targets
            .iter()
            .map(|l| l.addr)
            .collect::<Vec<_>>(),
        cases
    );
    let found = insts(&r);
    for c in cases {
        assert!(found.contains(&(c, true)));
    }
    assert!(!found.contains(&(0x0800_0300, true)));
    assert!(r.unresolved.is_empty(), "{:?}", r.unresolved);
}

#[test]
fn cpu_fast_set_rounds_to_an_eight_word_copy() {
    let mut a = Asm::new();
    let e = BASE + 0x100;
    let src = BASE + 0x400;
    let dst = 0x0300_0000;
    a.arm(
        e,
        &[
            a_ldr_lit(0, e, e + 20),
            a_ldr_lit(1, e + 4, e + 24),
            0xE3A0_2005,
            a_swi(0x0C),
            A_BX_LR,
            src,
            dst,
        ],
    );
    a.arm(src, &[A_BX_LR; 8]);
    let r = a.run(e);
    assert_eq!(r.copies.len(), 1);
    let c = &r.copies[0];
    assert_eq!(
        (c.kind, c.src, c.dst, c.len()),
        (CopyKind::CpuFastSet, Some(src), dst, 32)
    );
}

#[test]
fn cpuset_copy_to_iwram_is_lifted_at_its_run_address() {
    let mut a = Asm::new();
    let e = 0x0800_0100;
    let src = 0x0800_0400;
    a.arm(
        e,
        &[
            a_ldr_lit(0, e, e + 0x24),
            a_ldr_lit(1, e + 4, e + 0x28),
            a_ldr_lit(2, e + 8, e + 0x2C),
            a_swi(0x0B),
            a_ldr_lit(0, e + 0x10, e + 0x28),
            A_MOV_LR_PC,
            a_bx(0),
            a_b(e + 0x1C, e + 0x1C),
            0,
            src,
            0x0300_0000,
            2 | 1 << 26,
        ],
    );
    a.arm(src, &[A_MOV_R0_1, A_BX_LR]);
    let r = a.run(e);
    assert_eq!(r.copies.len(), 1);
    let c = &r.copies[0];
    assert_eq!(c.kind, CopyKind::CpuSet);
    assert_eq!((c.src, c.dst, c.len()), (Some(src), 0x0300_0000, 8));
    let ram = Loc {
        addr: 0x0300_0000,
        thumb: false,
        copy: Some(0),
    };
    let f = r.functions.get(&ram).expect("function in IWRAM");
    assert_eq!(f.instructions.len(), 2);
    let caller = r.functions.get(&Loc::rom(BASE, false)).expect("caller");
    assert!(
        caller
            .edges
            .iter()
            .any(|x| x.target == ram && x.kind == EdgeKind::LinkedJump)
    );
    assert!(insts(&r).contains(&(e + 0x1C, false)));
    assert_eq!(r.swis.len(), 1);
}

/// ROM code at `e` that copies the three words at each of `srcs` to
/// `0x03000000` with `CpuSet` and calls them there, the last after storing
/// `store` (address, word) when given.
fn copies_and_calls(a: &mut Asm, e: u32, srcs: &[u32], store: Option<(u32, u32)>) {
    let pool = e + 0x100;
    let mut code = Vec::new();
    let mut lits: Vec<u32> = Vec::new();
    let lit = |code: &Vec<u32>, rd: u32, v: u32, lits: &mut Vec<u32>| {
        let at = e + 4 * code.len() as u32;
        let k = lits.iter().position(|x| *x == v).unwrap_or_else(|| {
            lits.push(v);
            lits.len() - 1
        });
        a_ldr_lit(rd, at, pool + 4 * k as u32)
    };
    for (i, &src) in srcs.iter().enumerate() {
        code.push(lit(&code, 0, src, &mut lits));
        code.push(lit(&code, 1, 0x0300_0000, &mut lits));
        code.push(lit(&code, 2, 3 | 1 << 26, &mut lits));
        code.push(a_swi(0x0B));
        if i + 1 == srcs.len()
            && let Some((addr, word)) = store
        {
            code.push(lit(&code, 0, addr, &mut lits));
            code.push(lit(&code, 1, word, &mut lits));
            code.push(a_str(1, 0));
        }
        code.push(lit(&code, 0, 0x0300_0000, &mut lits));
        code.push(A_MOV_LR_PC);
        code.push(a_bx(0));
    }
    let end = e + 4 * code.len() as u32;
    code.push(a_b(end, end));
    a.arm(e, &code);
    a.arm(pool, &lits);
}

#[test]
fn a_constant_stored_into_code_in_ram_makes_a_rewrite_with_entries_in_both() {
    let mut a = Asm::new();
    let e = 0x0800_0100;
    let src = 0x0800_0400;
    a.arm(src, &[A_MOV_R0_1, A_MOV_R0_1, A_BX_LR]);
    copies_and_calls(&mut a, e, &[src], Some((0x0300_0004, A_BX_LR)));
    let r = a.run(e);
    assert_eq!(r.copies.len(), 2, "{:?}", r.copies);
    let w = &r.copies[1];
    assert_eq!(w.kind, CopyKind::Rewrite(0));
    assert_eq!(w.dst, 0x0300_0000);
    assert_eq!(&w.bytes[4..8], &A_BX_LR.to_le_bytes());
    assert_eq!(&w.bytes[..4], &r.copies[0].bytes[..4]);
    for copy in [0, 1] {
        let l = Loc {
            addr: 0x0300_0004,
            thumb: false,
            copy: Some(copy),
        };
        let f = r
            .functions
            .get(&l)
            .expect("an entry at the rewritten instruction");
        assert_eq!(f.origin, Origin::Rewritten);
        assert_eq!(f.instructions.len(), if copy == 0 { 2 } else { 1 });
    }
    assert!(!r.functions.contains_key(&Loc {
        addr: 0x0300_0000,
        thumb: false,
        copy: Some(1),
    }));
}

#[test]
fn a_field_set_to_an_unknown_value_makes_a_rewrite_for_each_value() {
    let mut a = Asm::new();
    let e = 0x0800_0100;
    let src = 0x0800_0400;
    let lsr = 0xE1A0_0120;
    let w = 0x0300_0000;
    a.arm(
        src,
        &[
            lsr,
            A_BX_LR,
            0xE24F_1010,
            0xE591_2000,
            0xE3C2_2D3E,
            0xE182_2380,
            0xE581_2000,
            A_BX_LR,
        ],
    );
    let pool = e + 0x80;
    a.arm(
        e,
        &[
            a_ldr_lit(0, e, pool),
            a_ldr_lit(1, e + 4, pool + 4),
            a_ldr_lit(2, e + 8, pool + 8),
            a_swi(0x0B),
            a_ldr_lit(0, e + 0x10, pool + 12),
            A_MOV_LR_PC,
            a_bx(0),
            a_ldr_lit(0, e + 0x1C, pool + 4),
            A_MOV_LR_PC,
            a_bx(0),
            a_b(e + 0x28, e + 0x28),
        ],
    );
    a.arm(pool, &[src, w, 8 | 1 << 26, w + 8]);
    let r = a.run(e);
    let rewrites: Vec<_> = r
        .copies
        .iter()
        .filter(|c| c.kind == CopyKind::Rewrite(0))
        .collect();
    assert_eq!(rewrites.len(), 31, "{:?}", r.copies);
    let shifts: BTreeSet<u32> = rewrites
        .iter()
        .map(|c| {
            let v = u32::from_le_bytes(c.bytes[..4].try_into().expect("a word"));
            assert_eq!(v & !0xF80, lsr & !0xF80);
            (v >> 7) & 31
        })
        .collect();
    assert_eq!(shifts.len(), 31);
    assert!(!shifts.contains(&((lsr >> 7) & 31)));
    for copy in [0, 1, 31] {
        assert!(r.functions.contains_key(&Loc {
            addr: w,
            thumb: false,
            copy: Some(copy),
        }));
    }
}

#[test]
fn rewrites_stop_at_a_total_size() {
    let mut a = Asm::new();
    a.rom.resize(0x4_1000, 0);
    let e = 0x0800_0100;
    let src = 0x0800_0400;
    let lsr = 0xE1A0_0120;
    let w = 0x0200_0000;
    a.arm(
        src,
        &[
            lsr,
            A_BX_LR,
            0xE24F_1010,
            0xE591_2000,
            0xE3C2_2D3E,
            0xE182_2380,
            0xE581_2000,
            A_BX_LR,
        ],
    );
    let pool = e + 0x80;
    a.arm(
        e,
        &[
            a_ldr_lit(0, e, pool),
            a_ldr_lit(1, e + 4, pool + 4),
            a_ldr_lit(2, e + 8, pool + 8),
            a_swi(0x0B),
            a_ldr_lit(0, e + 0x10, pool + 12),
            A_MOV_LR_PC,
            a_bx(0),
            a_ldr_lit(0, e + 0x1C, pool + 4),
            A_MOV_LR_PC,
            a_bx(0),
            a_b(e + 0x28, e + 0x28),
        ],
    );
    a.arm(pool, &[src, w, 0x1_0000 | 1 << 26, w + 8]);
    let r = a.run(e);
    let rewrites = r
        .copies
        .iter()
        .filter(|c| c.kind == CopyKind::Rewrite(0))
        .count();
    assert!(rewrites < 31, "{rewrites} rewrites");
    assert!(r.limits.contains(&Limit::Rewrites));
}

#[test]
fn copies_with_other_code_at_one_address_get_entries_where_they_differ() {
    let mut a = Asm::new();
    let e = 0x0800_0100;
    let (s1, s2) = (0x0800_0400, 0x0800_0480);
    a.arm(s1, &[A_MOV_R0_1, A_MOV_R0_1, A_BX_LR]);
    a.arm(s2, &[A_MOV_R0_1, 0xE3A0_0002, A_BX_LR]);
    copies_and_calls(&mut a, e, &[s1, s2], None);
    let r = a.run(e);
    assert_eq!(r.copies.len(), 2, "{:?}", r.copies);
    for copy in [0, 1] {
        let l = Loc {
            addr: 0x0300_0004,
            thumb: false,
            copy: Some(copy),
        };
        assert_eq!(
            r.functions.get(&l).map(|f| f.origin),
            Some(Origin::Rewritten),
            "{:?}",
            r.functions.keys().collect::<Vec<_>>()
        );
        assert!(!r.functions.contains_key(&Loc {
            addr: 0x0300_0008,
            ..l
        }));
    }
}

#[test]
fn irq_vector_store_roots_the_handler() {
    let mut a = Asm::new();
    let e = 0x0800_0100;
    a.arm(
        e,
        &[
            a_ldr_lit(0, e, e + 0x10),
            a_ldr_lit(1, e + 4, e + 0x14),
            a_str(0, 1),
            a_b(e + 0xC, e + 0xC),
            0x0800_0300,
            0x0300_7FFC,
        ],
    );
    a.arm(0x0800_0300, &[A_BX_LR]);
    let r = a.run(e);
    let h = Loc::rom(0x0800_0300, false);
    assert_eq!(r.irq_handlers, vec![h]);
    assert_eq!(r.functions[&h].origin, Origin::Irq);
}

#[test]
fn pointer_stored_in_ram_resolves_a_later_call() {
    let mut a = Asm::new();
    let e = 0x0800_0100;
    a.arm(
        e,
        &[
            a_ldr_lit(0, e, e + 0x24),
            a_ldr_lit(1, e + 4, e + 0x28),
            a_str(0, 1),
            0xE591_0000,
            A_MOV_LR_PC,
            a_bx(0),
            a_b(e + 0x18, e + 0x18),
            0,
            0,
            0x0800_0301,
            0x0300_1000,
        ],
    );
    a.thumb(0x0800_0300, &[T_MOVS_R0_1, T_BX_LR]);
    let r = a.run(e);
    let t = Loc::rom(0x0800_0300, true);
    assert!(r.functions.contains_key(&t));
    assert!(
        r.functions[&Loc::rom(BASE, false)]
            .edges
            .iter()
            .any(|x| x.target == t && x.kind == EdgeKind::Pointer)
    );
    assert!(insts(&r).contains(&(e + 0x18, false)));
}

#[test]
fn unknown_targets_are_listed_not_guessed() {
    let mut a = Asm::new();
    let e = 0x0800_0100;
    a.arm(e, &[0xE591_0000, a_bx(0)]);
    let r = a.run(e);
    assert_eq!(insts(&r), set(&[arm(&[BASE, e, e + 4])]));
    assert_eq!(r.unresolved.len(), 1);
    assert_eq!(r.unresolved[0].kind, UnresolvedKind::IndirectJump);
    assert_eq!(r.unresolved[0].at, Loc::rom(e + 4, false));
}

#[test]
fn thumb_code_address_in_a_pool_is_an_entry_once_it_lifts_cleanly() {
    let mut a = Asm::new();
    let t = 0x0800_0200;
    a.arm(
        0x0800_0100,
        &[a_ldr_lit(0, 0x0800_0100, 0x0800_0108), a_bx(0), t | 1],
    );
    a.thumb(
        t,
        &[
            t_ldr_lit(0, t, t + 8),
            t_ldr_lit(1, t + 2, t + 0xC),
            T_STR_R0_R4,
            T_BX_LR,
        ],
    );
    a.w32(t + 8, 0x0800_0301);
    a.w32(t + 0xC, 0x0800_0381);
    a.thumb(0x0800_0300, &[T_MOVS_R0_1, T_BX_LR]);
    a.thumb(0x0800_0380, &[0xDE00]);
    let r = a.run(0x0800_0100);
    let good = Loc::rom(0x0800_0300, true);
    assert_eq!(r.functions[&good].origin, Origin::AddressTaken);
    assert!(!r.functions.contains_key(&Loc::rom(0x0800_0380, true)));
}

#[test]
fn shared_epilogue_reached_by_bl_ends_the_callers_frame() {
    let mut a = Asm::new();
    let t = 0x0800_0200;
    a.arm(
        0x0800_0100,
        &[a_ldr_lit(0, 0x0800_0100, 0x0800_0108), a_bx(0), t | 1],
    );
    let epi = 0x0800_0240;
    let bl = t_bl(t + 2, epi);
    a.thumb(t, &[T_PUSH_LR, bl[0], bl[1], 0xFFFF, 0xFFFF]);
    a.thumb(epi, &[T_POP_R0, t_bx(0)]);
    let r = a.run(0x0800_0100);
    let found = insts(&r);
    assert!(!found.contains(&(t + 6, true)));
    assert!(r.functions[&Loc::rom(BASE, false)].returns);
    assert!(r.unresolved.is_empty(), "{:?}", r.unresolved);
}

#[test]
fn multiboot_image_runs_from_work_ram_at_its_entry() {
    let mut mb = synth::multiboot(0x400);
    let at = |a: u32| (a - 0x0200_0000) as usize;
    let e = 0x0200_0100;
    for (i, w) in [
        a_ldr_lit(0, e, e + 0x10),
        A_MOV_LR_PC,
        a_bx(0),
        a_b(e + 0xC, e + 0xC),
        0x0200_0201,
    ]
    .iter()
    .enumerate()
    {
        mb[at(e) + 4 * i..at(e) + 4 * i + 4].copy_from_slice(&w.to_le_bytes());
    }
    mb[at(0x0200_0200)..at(0x0200_0204)]
        .copy_from_slice(&[T_MOVS_R0_1.to_le_bytes(), T_BX_LR.to_le_bytes()].concat());
    let r = analyze_multiboot(&mb).expect("multiboot image analyzes");
    assert_eq!(r.copies[0].kind, CopyKind::Load);
    assert_eq!((r.copies[0].dst, r.copies[0].len()), (0x0200_0000, 0x400));
    let ram = |addr, thumb| Loc {
        addr,
        thumb,
        copy: Some(0),
    };
    let found: BTreeSet<Loc> = r.instructions().keys().copied().collect();
    for l in [
        ram(0x0200_00C0, false),
        ram(e, false),
        ram(e + 0xC, false),
        ram(0x0200_0200, true),
        ram(0x0200_0202, true),
    ] {
        assert!(found.contains(&l), "{l} missed");
    }
    assert_eq!(found.len(), 7);
    assert!(r.data.contains(&(e + 0x10, 4)));
    assert!(analyze(&mb).is_ok());
    assert!(analyze_multiboot(&synth::rom(&Spec::default())).is_err());
}

#[test]
fn dma3_copy_to_ewram_is_lifted_at_its_run_address() {
    let mut a = Asm::new();
    let e = 0x0800_0100;
    let src = 0x0800_0400;
    let dst = 0x0200_0100;
    a.arm(
        e,
        &[
            a_ldr_lit(0, e, e + 0x34),
            a_ldr_lit(1, e + 4, e + 0x38),
            a_str(1, 0),
            a_ldr_lit(1, e + 0xC, e + 0x3C),
            0xE580_1004,
            a_ldr_lit(1, e + 0x14, e + 0x40),
            0xE580_1008,
            a_ldr_lit(0, e + 0x1C, e + 0x3C),
            A_MOV_LR_PC,
            a_bx(0),
            a_b(e + 0x28, e + 0x28),
            0,
            0,
            0x0400_00D4,
            src,
            dst,
            0x8400_0002,
        ],
    );
    a.arm(src, &[A_MOV_R0_1, A_BX_LR]);
    let r = a.run(e);
    assert_eq!(r.copies.len(), 1);
    assert_eq!(r.copies[0].kind, CopyKind::Dma(3));
    assert_eq!((r.copies[0].dst, r.copies[0].len()), (dst, 8));
    let ram = Loc {
        addr: dst,
        thumb: false,
        copy: Some(0),
    };
    assert_eq!(r.functions[&ram].instructions.len(), 2);
}

#[test]
fn dma_ignores_the_low_bits_of_its_addresses() {
    let mut a = Asm::new();
    let e = 0x0800_0100;
    let src = 0x0800_0400;
    let dst = 0x0200_0100;
    a.arm(
        e,
        &[
            a_ldr_lit(0, e, e + 0x34),
            a_ldr_lit(1, e + 4, e + 0x38),
            a_str(1, 0),
            a_ldr_lit(1, e + 0xC, e + 0x3C),
            0xE580_1004,
            a_ldr_lit(1, e + 0x14, e + 0x40),
            0xE580_1008,
            a_ldr_lit(0, e + 0x1C, e + 0x3C),
            A_MOV_LR_PC,
            a_bx(0),
            a_b(e + 0x28, e + 0x28),
            0,
            0,
            0x0400_00D4,
            src | 1,
            dst | 2,
            0x8400_0002,
        ],
    );
    a.arm(src, &[A_MOV_R0_1, A_BX_LR]);
    let r = a.run(e);
    assert_eq!(r.copies.len(), 1);
    assert_eq!(r.copies[0].src, Some(src));
    assert_eq!(r.copies[0].kind, CopyKind::Dma(3));
    assert_eq!((r.copies[0].dst, r.copies[0].len()), (dst, 8));
    let ram = Loc {
        addr: dst,
        thumb: false,
        copy: Some(0),
    };
    assert_eq!(r.functions[&ram].instructions.len(), 2);
}

#[test]
fn copy_loop_called_with_constants_is_run_to_learn_ram_code() {
    let mut a = Asm::new();
    let t = 0x0800_0200;
    let src = 0x0800_0400;
    let copy = 0x0800_0280;
    a.arm(
        0x0800_0100,
        &[a_ldr_lit(0, 0x0800_0100, 0x0800_0108), a_bx(0), t | 1],
    );
    let bl = t_bl(t + 6, copy);
    a.thumb(
        t,
        &[
            t_ldr_lit(0, t, t + 0x10),
            t_ldr_lit(1, t + 2, t + 0x14),
            0x2208,
            bl[0],
            bl[1],
            t_ldr_lit(3, t + 0xA, t + 0x10),
            t_bx(3),
            0,
        ],
    );
    a.w32(t + 0x10, 0x0300_0000);
    a.w32(t + 0x14, src);
    a.thumb(
        copy,
        &[0x780B, 0x7003, 0x3001, 0x3101, 0x3A01, 0xD1F9, T_BX_LR],
    );
    a.arm(src, &[A_MOV_R0_1, A_BX_LR]);
    let r = a.run(0x0800_0100);
    assert_eq!(r.copies.len(), 1);
    assert_eq!(r.copies[0].kind, CopyKind::Run);
    assert_eq!(r.copies[0].src, None);
    assert_eq!(r.copies[0].len(), 8);
    let found: BTreeSet<Loc> = r.instructions().keys().copied().collect();
    let ram = |addr| Loc {
        addr,
        thumb: false,
        copy: Some(0),
    };
    assert!(found.contains(&ram(0x0300_0000)) && found.contains(&ram(0x0300_0004)));
}

#[test]
fn index_times_a_constant_reads_a_table_of_that_stride() {
    let mut a = Asm::new();
    let t = 0x0800_0200;
    a.arm(
        0x0800_0100,
        &[a_ldr_lit(1, 0x0800_0100, 0x0800_0108), a_bx(1), t | 1],
    );
    let table = 0x0800_0300;
    a.thumb(
        t,
        &[
            0x210C,
            0x4348,
            t_ldr_lit(2, t + 4, t + 0xC),
            0x5810,
            t_bx(0),
            0,
        ],
    );
    a.w32(t + 0xC, table);
    let cases = [0x0800_0340, 0x0800_0350];
    for (i, c) in cases.iter().enumerate() {
        a.arm(table + 12 * i as u32, &[c | 1, 0, 0]);
        a.thumb(*c, &[T_MOVS_R0_1, T_BX_LR]);
    }
    a.w32(table + 24, 0x1234_5678);
    let r = a.run(0x0800_0100);
    let found = insts(&r);
    for c in cases {
        assert!(found.contains(&(c, true)), "{c:#x} missed");
    }
    assert!(r.data.contains(&(table, 4)) && r.data.contains(&(table + 12, 4)));
    assert!(!found.iter().any(|(x, _)| (table..table + 0x30).contains(x)));
}

#[test]
fn only_literal_loads_read_the_copy_of_ram_code_as_constants() {
    let mut a = Asm::new();
    let e = 0x0800_0100;
    let src = 0x0800_0400;
    a.arm(
        e,
        &[
            a_ldr_lit(0, e, e + 0x24),
            a_ldr_lit(1, e + 4, e + 0x28),
            a_ldr_lit(2, e + 8, e + 0x2C),
            a_swi(0x0B),
            a_ldr_lit(0, e + 0x10, e + 0x28),
            A_MOV_LR_PC,
            a_bx(0),
            a_b(e + 0x1C, e + 0x1C),
            0,
            src,
            0x0300_0000,
            8 | 1 << 26,
        ],
    );
    a.arm(
        src,
        &[
            a_ldr_lit(1, 0x0300_0000, 0x0300_0018),
            0xE5D1_0000,
            0xE350_0000,
            0x012F_FF1E,
            A_MOV_R0_1,
            A_BX_LR,
            0x0300_001C,
            0,
        ],
    );
    let r = a.run(e);
    let ram = |addr| Loc {
        addr,
        thumb: false,
        copy: Some(0),
    };
    let f = &r.functions[&ram(0x0300_0000)];
    assert_eq!(
        f.instructions.keys().map(|l| l.addr).collect::<Vec<_>>(),
        (0..6).map(|i| 0x0300_0000 + 4 * i).collect::<Vec<_>>()
    );
    assert!(r.data.contains(&(0x0300_0018, 4)));
    assert!(!r.data.iter().any(|(x, _)| *x == 0x0300_001C));
}

#[test]
fn jump_to_another_functions_entry_returns_where_that_function_returns() {
    let mut a = Asm::new();
    let t = 0x0800_0200;
    let f = 0x0800_0280;
    let veneer = 0x0800_0260;
    a.arm(
        0x0800_0100,
        &[a_ldr_lit(0, 0x0800_0100, 0x0800_0108), a_bx(0), t | 1],
    );
    let call_f = t_bl(t + 2, f);
    let call_v = t_bl(t + 6, veneer);
    a.thumb(
        t,
        &[
            T_PUSH_LR,
            call_f[0],
            call_f[1],
            call_v[0],
            call_v[1],
            T_MOVS_R0_1,
            T_POP_R0,
            t_bx(0),
        ],
    );
    a.thumb(veneer, &[t_ldr_lit(3, veneer, veneer + 4), t_bx(3)]);
    a.w32(veneer + 4, f | 1);
    a.thumb(f, &[T_MOVS_R0_1, T_BX_LR]);
    let r = a.run(0x0800_0100);
    let found = insts(&r);
    assert!(found.contains(&(t + 0xA, true)));
    assert!(found.contains(&(t + 0xE, true)));
    let v = &r.functions[&Loc::rom(veneer, true)];
    assert!(v.returns);
    assert!(
        v.edges
            .iter()
            .any(|x| x.target == Loc::rom(f, true) && x.kind == EdgeKind::Tail)
    );
}

#[test]
fn masked_index_reads_only_the_entries_it_can_reach() {
    let mut a = Asm::new();
    let t = 0x0800_0200;
    a.arm(
        0x0800_0100,
        &[a_ldr_lit(1, 0x0800_0100, 0x0800_0108), a_bx(1), t | 1],
    );
    let table = 0x0800_0300;
    a.thumb(
        t,
        &[
            0x220C,
            0x4010,
            t_ldr_lit(1, t + 4, t + 0xC),
            0x5808,
            t_bx(0),
            0,
        ],
    );
    a.w32(t + 0xC, table);
    let cases: Vec<u32> = (0..5).map(|i| 0x0800_0340 + 0x10 * i).collect();
    for (i, c) in cases.iter().enumerate() {
        a.w32(table + 4 * i as u32, *c);
        a.arm(*c, &[A_MOV_R0_1, A_BX_LR]);
    }
    let r = a.run(0x0800_0100);
    let found = insts(&r);
    for c in &cases[..4] {
        assert!(found.contains(&(*c, false)), "{c:#x} missed");
    }
    assert!(!found.contains(&(cases[4], false)));
    assert!(!r.data.contains(&(table + 16, 4)));
}

#[test]
fn rom_table_ends_where_the_next_table_starts() {
    let mut a = Asm::new();
    let e = 0x0800_0100;
    let (t, u) = (0x0800_0200, 0x0800_0240);
    a.arm(
        e,
        &[
            a_ldr_lit(0, e, e + 0x20),
            A_MOV_LR_PC,
            a_bx(0),
            a_ldr_lit(0, e + 0xC, e + 0x24),
            A_MOV_LR_PC,
            a_bx(0),
            a_b(e + 0x18, e + 0x18),
            0,
            t | 1,
            u | 1,
        ],
    );
    let (ta, tb) = (0x0800_0300, 0x0800_030C);
    for (f, table) in [(t, ta), (u, tb)] {
        a.thumb(
            f,
            &[
                T_LSLS_R0_R0_2,
                t_ldr_lit(1, f + 2, f + 0xC),
                0x5808,
                t_bx(0),
                0,
                0,
            ],
        );
        a.w32(f + 0xC, table);
    }
    let cases: Vec<u32> = (0..5).map(|i| 0x0800_0340 + 0x10 * i).collect();
    for (i, c) in cases.iter().enumerate() {
        a.w32(ta + 4 * i as u32, *c);
        a.arm(*c, &[A_MOV_R0_1, A_BX_LR]);
    }
    a.w32(tb + 8, 0x1234_5678);
    let r = a.run(e);
    let body = |f: u32| -> BTreeSet<u32> {
        r.functions[&Loc::rom(f, true)]
            .instructions
            .keys()
            .map(|l| l.addr)
            .collect()
    };
    let (bt, bu) = (body(t), body(u));
    for c in &cases[..3] {
        assert!(bt.contains(c) && !bu.contains(c), "{c:#x}");
    }
    for c in &cases[3..] {
        assert!(bu.contains(c) && !bt.contains(c), "{c:#x}");
    }
}

#[test]
fn copy_loop_bounded_by_a_register_past_r3_is_run_with_it() {
    let mut a = Asm::new();
    let e = 0x0800_0100;
    let copy = 0x0800_0200;
    let src = 0x0800_0400;
    a.arm(
        e,
        &[
            a_ldr_lit(1, e, e + 0x28),
            a_ldr_lit(2, e + 4, e + 0x2C),
            a_ldr_lit(4, e + 8, e + 0x30),
            0xEB00_0000 | ((copy - (e + 0xC + 8)) >> 2),
            a_ldr_lit(0, e + 0x10, e + 0x2C),
            A_MOV_LR_PC,
            a_bx(0),
            a_b(e + 0x1C, e + 0x1C),
            0,
            0,
            src,
            0x0300_0000,
            0x0300_0008,
        ],
    );
    a.arm(
        copy,
        &[0xE491_3004, 0xE482_3004, 0xE152_0004, 0xBAFF_FFFB, A_BX_LR],
    );
    a.arm(src, &[A_MOV_R0_1, A_BX_LR]);
    let r = a.run(e);
    assert_eq!(r.copies.len(), 1);
    assert_eq!(r.copies[0].kind, CopyKind::Run);
    assert_eq!((r.copies[0].dst, r.copies[0].len()), (0x0300_0000, 8));
    let ram = Loc {
        addr: 0x0300_0000,
        thumb: false,
        copy: Some(0),
    };
    assert_eq!(r.functions[&ram].instructions.len(), 2);
}

#[test]
fn a_call_that_writes_no_psr_keeps_the_mode() {
    let mut a = Asm::new();
    let e = 0x0800_0100;
    let leaf = 0x0800_0200;
    a.arm(
        e,
        &[
            0xEB00_003E,
            0xE329_F011,
            0xE369_F01F,
            0xE25F_F004,
            0xE3A0_0000,
            0xEAFF_FFFE,
        ],
    );
    a.arm(leaf, &[A_MOV_R0_1, A_BX_LR]);
    let r = a.run(e);
    assert!(insts(&r).contains(&(e + 0x10, false)), "{:?}", r.unresolved);
    assert!(r.unresolved.is_empty(), "{:?}", r.unresolved);
}

#[test]
fn a_callee_starts_in_the_mode_of_its_callers() {
    let mut a = Asm::new();
    let e = 0x0800_0100;
    let f = 0x0800_0200;
    a.arm(e, &[0xEB00_003E, 0xEAFF_FFFE]);
    a.arm(
        f,
        &[0xE329_F011, 0xE369_F01F, 0xE25F_F004, 0xE3A0_0000, A_BX_LR],
    );
    let r = a.run(e);
    assert!(insts(&r).contains(&(f + 0xC, false)), "{:?}", r.unresolved);
    assert!(r.unresolved.is_empty(), "{:?}", r.unresolved);
}

#[test]
fn a_word_stored_through_an_argument_reads_back() {
    let mut a = Asm::new();
    let e = 0x0800_0100;
    let f = 0x0800_0200;
    a.arm(e, &[0xE3A0_1403, 0xEB00_003D, 0xEAFF_FFFE]);
    a.arm(
        f,
        &[0xE28F_0008, 0xE581_0000, 0xE891_8000, 0xE7FF_DEFE, A_BX_LR],
    );
    let r = a.run(e);
    assert!(insts(&r).contains(&(f + 0x10, false)), "{:?}", r.unresolved);
    assert!(!insts(&r).contains(&(f + 0xC, false)));
    assert!(r.unresolved.is_empty(), "{:?}", r.unresolved);
}

#[test]
fn a_linked_jump_through_an_unknown_pointer_is_a_call() {
    let mut a = Asm::new();
    let e = 0x0800_0100;
    a.arm(
        e,
        &[
            a_ldr_lit(1, e, e + 0x18),
            0xE591_0000,
            0xE28F_E000,
            a_bx(0),
            A_MOV_R0_1,
            a_b(e + 0x14, e + 0x14),
            0x0300_1000,
        ],
    );
    let r = a.run(e);
    let f = &r.functions[&Loc::rom(BASE, false)];
    assert!(f.linked.contains(&Loc::rom(e + 0xC, false)));
    assert!(insts(&r).contains(&(e + 0x10, false)));
}

#[test]
fn a_table_copied_through_a_wrapper_and_moved_in_ram_resolves_a_jump() {
    let mut a = Asm::new();
    let t = 0x0800_0200;
    let wrap = 0x0800_0280;
    let copy = 0x0800_02C0;
    let cb = 0x0800_0340;
    let rom_tab = 0x0800_0400;
    let (ram_a, ram_b, var) = (0x0300_0100, 0x0300_0200, 0x0300_0300);
    a.arm(
        0x0800_0100,
        &[a_ldr_lit(0, 0x0800_0100, 0x0800_0108), a_bx(0), t | 1],
    );
    let bl_wrap = t_bl(t + 2, wrap);
    let bl_copy = t_bl(t + 0xC, copy);
    a.thumb(
        t,
        &[
            t_ldr_lit(0, t, t + 0x20),
            bl_wrap[0],
            bl_wrap[1],
            t_ldr_lit(0, t + 6, t + 0x24),
            t_ldr_lit(1, t + 8, t + 0x28),
            0x2208,
            bl_copy[0],
            bl_copy[1],
            t_ldr_lit(2, t + 0x10, t + 0x2C),
            0x6812,
            0x00D2,
            t_ldr_lit(3, t + 0x16, t + 0x24),
            0x189B,
            0x6858,
            t_bx(0),
            0,
        ],
    );
    a.arm(t + 0x20, &[rom_tab, ram_b, ram_a, var]);
    let bl = t_bl(wrap + 8, copy);
    a.thumb(
        wrap,
        &[
            T_PUSH_LR,
            0x1C01,
            t_ldr_lit(0, wrap + 4, wrap + 0x10),
            0x2208,
            bl[0],
            bl[1],
            T_POP_R0,
            t_bx(0),
        ],
    );
    a.w32(wrap + 0x10, ram_a);
    a.thumb(
        copy,
        &[0x680B, 0x6003, 0x3004, 0x3104, 0x3A04, 0xD1F9, T_BX_LR],
    );
    a.arm(rom_tab, &[0, cb | 1]);
    a.thumb(cb, &[T_MOVS_R0_1, T_BX_LR]);
    let r = a.run(0x0800_0100);
    assert!(
        r.copies.iter().any(|c| c.dst == ram_a && c.len() == 8),
        "{:?}",
        r.copies
    );
    assert!(insts(&r).contains(&(cb, true)), "{:?}", r.unresolved);
}

#[test]
fn ldm_loading_the_pc_reads_back_words_stored_through_one_base() {
    let mut a = Asm::new();
    let e = 0x0800_0100;
    let lab = e + 0x20;
    a.arm(
        e,
        &[
            0xE28F_0000 | (lab - (e + 8)),
            0xE586_0000,
            0xE586_0004,
            0xE1A0_0006,
            0xE8B0_0000,
        ],
    );
    a.arm(lab, &[A_MOV_R0_1, a_b(lab + 4, lab + 4)]);
    let r = a.run(e);
    assert!(insts(&r).contains(&(lab, false)), "{:?}", r.unresolved);
    assert!(r.unresolved.is_empty(), "{:?}", r.unresolved);
}

#[test]
fn an_arm_return_popped_with_a_post_indexed_load_returns() {
    let mut a = Asm::new();
    let e = 0x0800_0100;
    let f = 0x0800_0200;
    a.arm(e, &[a_b(e, f) | 0x0100_0000, a_b(e + 4, e + 4)]);
    a.arm(f, &[0xE52D_E004, A_MOV_R0_1, 0xE49D_E004, A_BX_LR]);
    let r = a.run(e);
    let callee = r.functions.get(&Loc::rom(f, false)).expect("callee");
    assert!(callee.returns);
    assert!(r.unresolved.is_empty(), "{:?}", r.unresolved);
}

#[test]
fn a_hint_is_a_root_of_its_own() {
    let mut a = Asm::new();
    a.arm(BASE + 0xC0, &[0xE59F_0004, a_bx(0), 0, 0x0800_0201]);
    a.thumb(BASE + 0x200, &[0x2001, t_bx(14)]);
    a.entry_to(BASE + 0xC0);
    let plain = analyze(&a.rom).expect("analyzes");
    assert!(!plain.functions.contains_key(&Loc::rom(BASE + 0x300, false)));
    a.arm(BASE + 0x300, &[0xE3A0_0002, A_BX_LR]);
    synth::fix_complement(&mut a.rom);
    let hint = Loc::rom(BASE + 0x300, false);
    let r = analyze_with(&a.rom, &[hint]).expect("analyzes");
    let f = r.functions.get(&hint).expect("the hint is a function");
    assert_eq!(f.origin, Origin::Hint);
    assert!(f.instructions.contains_key(&Loc::rom(BASE + 0x304, false)));
}

#[test]
fn a_function_only_a_rom_word_names_is_found() {
    let mut a = Asm::new();
    let e = 0x0800_0100;
    let f = 0x0800_0400;
    a.arm(e, &[a_b(e, e)]);
    a.w32(0x0800_0800, f | 1);
    a.thumb(f, &[T_PUSH_LR, T_MOVS_R0_1, T_POP_R0, 0x4700]);
    let r = a.run(e);
    let at = Loc::rom(f, true);
    assert_eq!(
        r.functions.get(&at).map(|g| g.origin),
        Some(Origin::AddressTaken)
    );
}
