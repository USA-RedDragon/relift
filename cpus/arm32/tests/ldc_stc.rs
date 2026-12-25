//! LDC and STC on the IR interpreter: every addressing mode (offset,
//! pre-indexed and post-indexed, up and down, literal) against
//! hand-computed addresses and writeback, the `arm.cp_load` and
//! `arm.cp_store` hooks with the coprocessor key, the one-word memory
//! access, the condition guard, and the Thumb-2 forms on ARMv7.
//! qemu-arm user mode has no oracle for them: it stops CP14 DTR LDC, STC
//! and MRC with an undefined-instruction signal.

use relift_cpu_arm32::decode::{Encoding, Profile, decode_a32_for, decode_t32_for};
use relift_cpu_arm32::lift::t32;
use relift_cpu_arm32::lift::{self, COND_FAIL, LiftError, VecMode};
use relift_cpu_arm32::regs::{self, Mode};
use relift_ir::interp::{self, Error, FlatMemory, Intrinsics, State};
use relift_ir::{Flow, Op};

const PC: u32 = 0x0800_0080;
const MEM: u32 = 0x0800_0000;
const BASE: u32 = 0x0800_0040;
const KEY: u128 = 14 << 5 | 5 << 1;

#[derive(Default)]
struct Hooks {
    calls: Vec<(&'static str, Vec<u128>)>,
    give: u128,
}

impl Intrinsics for Hooks {
    fn call(&mut self, name: &'static str, args: &[u128]) -> Result<u128, Error> {
        self.calls.push((name, args.to_vec()));
        Ok(if name == "arm.cp_store" { self.give } else { 0 })
    }
}

struct Cpu {
    st: State,
    mem: FlatMemory,
    hooks: Hooks,
    profile: Profile,
}

impl Cpu {
    fn new(profile: Profile) -> Cpu {
        let mut st = State::new(regs::regs_v6k().len());
        st.regs[regs::M.index()] = u128::from(Mode::Usr.bits());
        let mut bytes = vec![0; 0x100];
        for (i, b) in bytes.iter_mut().enumerate() {
            *b = i as u8;
        }
        Cpu {
            st,
            mem: FlatMemory {
                base: u64::from(MEM),
                bytes,
            },
            hooks: Hooks::default(),
            profile,
        }
    }
    fn r(&self, n: u32) -> u32 {
        self.st.regs[regs::r(n).index()] as u32
    }
    fn set_r(&mut self, n: u32, v: u32) {
        self.st.regs[regs::r(n).index()] = u128::from(v);
    }
    fn mem32(&self, a: u32) -> u32 {
        let o = (a - MEM) as usize;
        u32::from_le_bytes(self.mem.bytes[o..o + 4].try_into().unwrap())
    }
    /// Runs one A32 instruction; gives the next PC and whether the block
    /// syncs.
    fn arm(&mut self, word: u32) -> (u32, bool) {
        let l = lift::lift_for(word, PC, false, self.profile).expect("lifts");
        let sync = l.block.insts.iter().any(|i| matches!(i.op, Op::Sync));
        let out =
            interp::run(&l.block, &mut self.st, &mut self.mem, &mut self.hooks).expect("runs");
        let next = match out.flow {
            Flow::Trap(COND_FAIL) => PC + 4,
            _ => out.next as u32,
        };
        (next, sync)
    }
    /// Runs one Thumb-2 instruction (`hw1` first) outside an IT block.
    fn thumb(&mut self, hw1: u16, hw2: u16) {
        let word = u32::from(hw1) | u32::from(hw2) << 16;
        let l = t32::lift_thumb(word, PC, self.profile, VecMode::SCALAR, 0).expect("lifts");
        interp::run(
            &l.lifted.block,
            &mut self.st,
            &mut self.mem,
            &mut self.hooks,
        )
        .expect("runs");
    }
}

/// An A32 LDC or STC word: condition AL, coprocessor 14, CRd 5, D 0.
fn word(load: bool, p: u32, u: u32, w: u32, rn: u32, imm8: u32) -> u32 {
    0xec00_0000
        | p << 24
        | u << 23
        | w << 21
        | u32::from(load) << 20
        | rn << 16
        | 5 << 12
        | 14 << 8
        | imm8
}

/// The addressing modes: P, U, W, the access address and the base
/// register after it, for the base `BASE` and the offset 8 (imm8 2).
const MODES: &[(u32, u32, u32, u32, u32)] = &[
    (1, 1, 0, BASE + 8, BASE),
    (1, 0, 0, BASE - 8, BASE),
    (1, 1, 1, BASE + 8, BASE + 8),
    (1, 0, 1, BASE - 8, BASE - 8),
    (0, 1, 1, BASE, BASE + 8),
    (0, 0, 1, BASE, BASE - 8),
];

#[test]
fn ldc_and_stc_decode_on_v6k_and_v7_only() {
    let ldc = word(true, 1, 1, 0, 1, 2);
    let stc = word(false, 1, 1, 0, 1, 2);
    let lit = word(true, 1, 1, 0, 15, 2);
    for p in [Profile::V6k, Profile::V7] {
        assert_eq!(decode_a32_for(ldc, p), Some(Encoding::LDC_i_A1));
        assert_eq!(decode_a32_for(stc, p), Some(Encoding::STC_A1));
        assert_eq!(decode_a32_for(lit, p), Some(Encoding::LDC_i_A1));
    }
    for p in [Profile::V3, Profile::V4t, Profile::V5te] {
        assert_eq!(decode_a32_for(ldc, p), None);
        assert_eq!(decode_a32_for(stc, p), None);
    }
    assert_eq!(
        decode_a32_for(0xed91_0a02, Profile::V6k),
        Some(Encoding::VLDR_A1)
    );
    assert_eq!(
        decode_a32_for(0xed81_0b02, Profile::V7),
        Some(Encoding::VSTR_A1)
    );
    assert_eq!(
        decode_t32_for(0xed91_5e02, Profile::V7),
        Some(Encoding::LDC_i_T1)
    );
    assert_eq!(
        decode_t32_for(0xed81_5e02, Profile::V7),
        Some(Encoding::STC_T1)
    );
}

#[test]
fn ldc_loads_one_word_into_the_hook_in_every_mode() {
    for p in [Profile::V6k, Profile::V7] {
        for &(pp, u, w, addr, after) in MODES {
            let mut c = Cpu::new(p);
            c.set_r(1, BASE);
            let (next, sync) = c.arm(word(true, pp, u, w, 1, 2));
            assert_eq!(next, PC + 4);
            assert!(sync, "LDC syncs");
            assert_eq!(c.r(1), after, "P{pp} U{u} W{w} writeback");
            let want = vec![KEY, u128::from(addr), u128::from(c.mem32(addr)), 1];
            assert_eq!(c.hooks.calls, vec![("arm.cp_load", want)]);
        }
    }
}

#[test]
fn stc_stores_the_hooks_word_in_every_mode() {
    for p in [Profile::V6k, Profile::V7] {
        for &(pp, u, w, addr, after) in MODES {
            let mut c = Cpu::new(p);
            c.set_r(2, BASE);
            c.hooks.give = 0xdead_beef;
            let before = c.mem32(addr + 4);
            let (next, _) = c.arm(word(false, pp, u, w, 2, 2));
            assert_eq!(next, PC + 4);
            assert_eq!(c.r(2), after, "P{pp} U{u} W{w} writeback");
            assert_eq!(c.mem32(addr), 0xdead_beef);
            assert_eq!(c.mem32(addr + 4), before, "one word");
            assert_eq!(
                c.hooks.calls,
                vec![("arm.cp_store", vec![KEY, u128::from(addr), 1])]
            );
        }
    }
}

#[test]
fn unaligned_addresses_access_the_aligned_word() {
    let mut c = Cpu::new(Profile::V6k);
    c.set_r(1, BASE + 3);
    c.arm(word(true, 1, 1, 1, 1, 1));
    let want = vec![KEY, u128::from(BASE + 7), u128::from(c.mem32(BASE + 4)), 1];
    assert_eq!(c.hooks.calls, vec![("arm.cp_load", want)]);
    assert_eq!(c.r(1), BASE + 7);
}

#[test]
fn ldc_literal_uses_the_aligned_pc_plus_eight() {
    let mut c = Cpu::new(Profile::V6k);
    c.arm(word(true, 1, 0, 0, 15, 4));
    let addr = PC + 8 - 16;
    let want = vec![KEY, u128::from(addr), u128::from(c.mem32(addr)), 1];
    assert_eq!(c.hooks.calls, vec![("arm.cp_load", want)]);
    let mut c = Cpu::new(Profile::V6k);
    c.arm(word(true, 0, 1, 0, 15, 4));
    let addr = PC + 8;
    let want = vec![KEY, u128::from(addr), u128::from(c.mem32(addr)), 1];
    assert_eq!(c.hooks.calls, vec![("arm.cp_load", want)]);
}

#[test]
fn a_failed_condition_skips_the_hooks_and_the_writeback() {
    let mut c = Cpu::new(Profile::V6k);
    c.set_r(1, BASE);
    c.hooks.give = 0x1234_5678;
    let before = c.mem32(BASE + 8);
    let ne = word(false, 1, 1, 1, 1, 2) & 0x0fff_ffff | 0x1000_0000;
    c.st.regs[regs::Z.index()] = 1;
    let (next, _) = c.arm(ne);
    assert_eq!(next, PC + 4);
    assert_eq!(c.r(1), BASE);
    assert_eq!(c.mem32(BASE + 8), before);
    assert!(c.hooks.calls.is_empty());
}

#[test]
fn other_crd_d_and_the_unindexed_form_are_not_ldc() {
    let other = word(true, 1, 1, 0, 1, 2) & !(0xf << 12) | 4 << 12;
    assert_eq!(decode_a32_for(other, Profile::V6k), None);
    let long = word(true, 1, 1, 0, 1, 2) | 1 << 22;
    assert_ne!(decode_a32_for(long, Profile::V6k), Some(Encoding::LDC_i_A1));
    let unindexed = word(true, 0, 0, 0, 1, 2);
    let lifted = lift::lift_for(unindexed, PC, false, Profile::V6k);
    assert!(
        decode_a32_for(unindexed, Profile::V6k).is_none()
            || matches!(lifted, Err(LiftError::Undefined(_)))
    );
}

#[test]
fn thumb2_ldc_and_stc_match_their_a32_forms() {
    let mut c = Cpu::new(Profile::V7);
    c.set_r(1, BASE);
    c.thumb(0xedb1, 0x5e02);
    assert_eq!(c.r(1), BASE + 8);
    let want = vec![KEY, u128::from(BASE + 8), u128::from(c.mem32(BASE + 8)), 1];
    assert_eq!(c.hooks.calls, vec![("arm.cp_load", want)]);
    let mut c = Cpu::new(Profile::V7);
    c.set_r(2, BASE);
    c.hooks.give = 0x0bad_f00d;
    c.thumb(0xec22, 0x5e02);
    assert_eq!(c.r(2), BASE - 8);
    assert_eq!(c.mem32(BASE), 0x0bad_f00d);
}
