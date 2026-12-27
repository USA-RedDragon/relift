//! The ARMv6K templates on the IR interpreter: every class lifts and runs,
//! with hand-checked results for the SIMD, saturating and multiply
//! families, and the classes qemu-arm user mode cannot check (CPS, SRS,
//! RFE, MCRR, MRRC, the hints, the exclusive monitor's hooks, the
//! privileged PSR fields). `tests/qemu/v6k.py` checks the user-mode
//! classes against qemu-arm.

use relift_cpu_arm32::decode::{Encoding, Profile, decode_a32_for, decode_t16_for, forms_for};
use relift_cpu_arm32::lift::{self, COND_FAIL, LiftError};
use relift_cpu_arm32::regs::{self, Bank, Mode};
use relift_ir::interp::{self, Error, FlatMemory, Intrinsics, State};
use relift_ir::{Flow, Op, Reg};

const PC: u32 = 0x0010_0100;
const MEM: u32 = 0x0800_0000;

#[derive(Default)]
struct Hooks {
    calls: Vec<(&'static str, Vec<u128>)>,
    load: u128,
    store: u128,
    read64: u128,
}

impl Intrinsics for Hooks {
    fn call(&mut self, name: &'static str, args: &[u128]) -> Result<u128, Error> {
        self.calls.push((name, args.to_vec()));
        Ok(match name {
            "arm.excl_load" => self.load,
            "arm.excl_store" => self.store,
            "arm.cp_read64" => self.read64,
            _ => 0,
        })
    }
}

struct Cpu {
    st: State,
    mem: FlatMemory,
    hooks: Hooks,
}

impl Cpu {
    fn new(mode: Mode) -> Cpu {
        let mut st = State::new(regs::regs_v6k().len());
        st.regs[regs::M.index()] = u128::from(mode.bits());
        Cpu {
            st,
            mem: FlatMemory {
                base: u64::from(MEM),
                bytes: vec![0; 0x100],
            },
            hooks: Hooks::default(),
        }
    }
    fn get(&self, r: Reg) -> u32 {
        self.st.regs[r.index()] as u32
    }
    fn put(&mut self, r: Reg, v: u32) {
        self.st.regs[r.index()] = u128::from(v);
    }
    fn r(&self, n: u32) -> u32 {
        self.get(regs::r(n))
    }
    fn set_r(&mut self, n: u32, v: u32) {
        self.put(regs::r(n), v);
    }
    fn ge(&self) -> u32 {
        self.get(regs::PSR_RSVD) >> 16 & 0xf
    }
    fn word(&mut self, a: u32, v: u32) {
        let o = (a - MEM) as usize;
        self.mem.bytes[o..o + 4].copy_from_slice(&v.to_le_bytes());
    }
    fn mem32(&self, a: u32) -> u32 {
        let o = (a - MEM) as usize;
        u32::from_le_bytes(self.mem.bytes[o..o + 4].try_into().unwrap())
    }
    /// Runs one instruction; gives the next PC and whether the block syncs.
    fn run(&mut self, word: u32, thumb: bool) -> (u32, bool) {
        self.asm(word, thumb, "")
    }
    /// [`Cpu::run`] of the instruction `what`.
    fn asm(&mut self, word: u32, thumb: bool, what: &str) -> (u32, bool) {
        let l =
            lift::lift_for(word, PC, thumb, Profile::V6k).unwrap_or_else(|e| panic!("{what}: {e}"));
        let sync = l.block.insts.iter().any(|i| matches!(i.op, Op::Sync));
        let out =
            interp::run(&l.block, &mut self.st, &mut self.mem, &mut self.hooks).expect("runs");
        let next = match out.flow {
            Flow::Trap(COND_FAIL) => PC + if thumb { 2 } else { 4 },
            _ => out.next as u32,
        };
        (next, sync)
    }
    fn arm(&mut self, word: u32, what: &str) -> u32 {
        self.asm(word, false, what).0
    }
}

#[test]
fn unpredictable_exclusive_pairs() {
    use Encoding::{LDREXD_A1, STREXD_A1};
    use Profile::{V6k, V7};

    let cases = [
        (V6k, 0xe1bf_ff9f, 0x0275_3534, LDREXD_A1),
        (V6k, 0xe1af_ff9f, 0x0240_9ce0, STREXD_A1),
        (V7, 0xe1bf_ff9f, 0x02ec_2b14, LDREXD_A1),
        (V7, 0x91b3_ff9f, 0x0246_72b0, LDREXD_A1),
        (V7, 0xe1af_ff9f, 0x021d_5e60, STREXD_A1),
    ];
    for (profile, word, pc, enc) in cases {
        let vec = lift::VecMode {
            len: if profile == V6k { 2 } else { 1 },
            stride: 1,
        };
        assert_eq!(
            lift::lift_vec(word, pc, false, profile, vec).err(),
            Some(LiftError::Unpredictable(enc))
        );
    }
}

#[test]
fn exclusive_pair_register_constraints() {
    for profile in [Profile::V6k, Profile::V7] {
        for word in [
            0xe1bf_0f9f,
            0xe1b2_1f9f,
            0xe1b2_ef9f,
            0xe1af_0f92,
            0xe1a1_0f93,
            0xe1a1_0f9e,
            0xe1a1_ff92,
            0xe1a1_1f92,
            0xe1a1_2f92,
            0xe1a1_3f92,
        ] {
            assert!(
                matches!(
                    lift::lift_for(word, 0, false, profile),
                    Err(LiftError::Unpredictable(_))
                ),
                "{word:#x}"
            );
        }
        for word in [0xe1be_cf9f, 0xe1ac_ef9c] {
            assert!(lift::lift_for(word, 0, false, profile).is_ok(), "{word:#x}");
        }
    }
}

#[test]
fn every_v6k_class_lifts_and_runs() {
    let v5: Vec<Encoding> = forms_for(Profile::V5te).iter().map(|f| f.0).collect();
    let mut new = 0;
    for &(enc, mask, value, thumb, _) in forms_for(Profile::V6k) {
        let word = if thumb { value } else { value & mask };
        let decoded = if thumb {
            decode_t16_for(word as u16, Profile::V6k)
        } else {
            decode_a32_for(word, Profile::V6k)
        };
        if v5.contains(&enc) {
            continue;
        }
        assert!(decoded.is_some(), "{} decodes", enc.name());
        new += 1;
        let mut c = Cpu::new(Mode::Svc);
        for n in 0..15 {
            c.set_r(n, MEM + 0x40);
        }
        c.put(regs::T, u32::from(thumb));
        match lift::lift_for(word, PC, thumb, Profile::V6k) {
            Ok(l) => {
                interp::run(&l.block, &mut c.st, &mut c.mem, &mut c.hooks)
                    .unwrap_or_else(|e| panic!("{} runs: {e}", enc.name()));
            }
            Err(LiftError::Unpredictable(_) | LiftError::Undefined(_)) => {}
            Err(e) => panic!("{}: {e}", enc.name()),
        }
    }
    assert_eq!(new, 123);
}

#[test]
fn armv6k_decodes_its_unconditional_and_hint_words() {
    let p = Profile::V6k;
    assert_eq!(decode_a32_for(0xf57f_f01f, p), Some(Encoding::CLREX_A1));
    assert_eq!(decode_a32_for(0xf101_0200, p), Some(Encoding::SETEND_A1));
    assert_eq!(decode_a32_for(0xf10c_0080, p), Some(Encoding::CPS_A1));
    assert_eq!(decode_a32_for(0xf96d_0513, p), Some(Encoding::SRS_A1));
    assert_eq!(decode_a32_for(0xf8bd_0a00, p), Some(Encoding::RFE_A1));
    assert_eq!(decode_a32_for(0xe320_f003, p), Some(Encoding::MSR_i_A1));
    assert_eq!(decode_a32_for(0xe12f_ff21, p), Some(Encoding::BXJ_A1));
    assert_eq!(decode_t16_for(0xb658, p), Some(Encoding::SETEND_T1));
    assert_eq!(decode_t16_for(0xb672, p), Some(Encoding::CPS_T1));
    assert_eq!(decode_a32_for(0xf57f_f01f, Profile::V5te), None);
    assert_eq!(decode_a32_for(0xe6bf_0f31, Profile::V5te), None);
    assert_eq!(decode_t16_for(0xba08, Profile::V5te), None);
}

#[test]
fn parallel_add_sets_ge_and_sel_picks_by_it() {
    let mut c = Cpu::new(Mode::Usr);
    c.set_r(1, 0x7fff_8000);
    c.set_r(2, 0x0001_8000);
    c.arm(0xe611_0f12, "SADD16 r0, r1, r2");
    assert_eq!(c.r(0), 0x8000_0000);
    assert_eq!(c.ge(), 0b1100);
    c.set_r(1, 0xff01_ff01);
    c.set_r(2, 0x0101_0101);
    c.arm(0xe651_0f92, "UADD8 r0, r1, r2");
    assert_eq!(c.r(0), 0x0002_0002);
    assert_eq!(c.ge(), 0b1010);
    c.set_r(3, 0xaabb_ccdd);
    c.set_r(4, 0x1122_3344);
    c.arm(0xe683_0fb4, "SEL r0, r3, r4");
    assert_eq!(c.r(0), 0xaa22_cc44);
    c.set_r(1, 0x7fff_0001);
    c.set_r(2, 0x0001_0003);
    c.arm(0xe621_0f12, "QADD16 r0, r1, r2");
    assert_eq!(c.r(0), 0x7fff_0004);
    c.arm(0xe661_0f72, "UQSUB16 r0, r1, r2");
    assert_eq!(c.r(0), 0x7ffe_0000);
}

#[test]
fn saturation_sets_q_and_extends_rotate() {
    let mut c = Cpu::new(Mode::Usr);
    c.set_r(1, 0x0001_0000);
    c.arm(0xe6a7_0011, "SSAT r0, #8, r1");
    assert_eq!(c.r(0), 0x7f);
    assert_eq!(c.get(regs::PSR_RSVD) >> 27 & 1, 1);
    c.set_r(1, 0x1234_80ff);
    c.arm(0xe6af_0471, "SXTB r0, r1, ROR #8");
    assert_eq!(c.r(0), 0xffff_ff80);
    c.set_r(2, 0x10);
    c.arm(0xe6f2_0071, "UXTAH r0, r2, r1");
    assert_eq!(c.r(0), 0x810f);
    c.arm(0xe6bf_0f31, "REV r0, r1");
    assert_eq!(c.r(0), 0xff80_3412);
    c.arm(0xe6ff_0fb1, "REVSH r0, r1");
    assert_eq!(c.r(0), 0xffff_ff80);
    c.set_r(2, 0xaaaa_bbbb);
    c.arm(0xe682_0811, "PKHBT r0, r2, r1, LSL #16");
    assert_eq!(c.r(0), 0x80ff_bbbb);
}

#[test]
fn dual_and_most_significant_word_multiplies() {
    let mut c = Cpu::new(Mode::Usr);
    c.set_r(1, 0x0002_0003);
    c.set_r(2, 0x0004_0005);
    c.set_r(3, 100);
    c.arm(0xe700_3211, "SMLAD r0, r1, r2, r3");
    assert_eq!(c.r(0), 2 * 4 + 3 * 5 + 100);
    c.arm(0xe700_f231, "SMUADX r0, r1, r2");
    assert_eq!(c.r(0), 2 * 5 + 3 * 4);
    c.set_r(1, 0x4000_0000);
    c.set_r(2, 0x4000_0000);
    c.arm(0xe750_f211, "SMMUL r0, r1, r2");
    assert_eq!(c.r(0), 0x1000_0000);
    c.set_r(4, 0xffff_ffff);
    c.set_r(5, 0xffff_ffff);
    c.set_r(1, 0xffff_ffff);
    c.set_r(2, 0xffff_ffff);
    c.arm(0xe045_4291, "UMAAL r4, r5, r1, r2");
    assert_eq!((c.r(4), c.r(5)), (0xffff_ffff, 0xffff_ffff));
    c.set_r(1, 0x0102_0304);
    c.set_r(2, 0x0403_0201);
    c.arm(0xe780_f211, "USAD8 r0, r1, r2");
    assert_eq!(c.r(0), 3 + 1 + 1 + 3);
}

#[test]
fn ldrex_and_strex_go_through_the_monitor_hooks() {
    let mut c = Cpu::new(Mode::Usr);
    c.set_r(1, MEM + 0x10);
    c.hooks.load = 0x1122_3344_5566_7788;
    c.arm(0xe191_0f9f, "LDREX r0, [r1]");
    assert_eq!(c.r(0), 0x5566_7788);
    c.arm(0xe1b1_2f9f, "LDREXD r2, r3, [r1]");
    assert_eq!((c.r(2), c.r(3)), (0x5566_7788, 0x1122_3344));
    c.arm(0xe1d1_0f9f, "LDREXB r0, [r1]");
    assert_eq!(c.r(0), 0x88);
    c.hooks.store = 1;
    c.set_r(4, 0xabcd_ef01);
    c.set_r(5, 0x2345_6789);
    c.arm(0xe1a1_0f94, "STREXD r0, r4, r5, [r1]");
    assert_eq!(c.r(0), 1);
    c.hooks.store = 0;
    c.arm(0xe1e1_0f94, "STREXH r0, r4, [r1]");
    assert_eq!(c.r(0), 0);
    let names: Vec<_> = c.hooks.calls.iter().map(|x| (x.0, x.1.clone())).collect();
    let a = u128::from(MEM + 0x10);
    assert_eq!(
        names,
        vec![
            ("arm.excl_load", vec![a, 4]),
            ("arm.excl_load", vec![a, 8]),
            ("arm.excl_load", vec![a, 1]),
            ("arm.excl_store", vec![a, 8, 0x2345_6789_abcd_ef01]),
            ("arm.excl_store", vec![a, 2, 0xef01]),
        ]
    );
    let mut c = Cpu::new(Mode::Usr);
    c.arm(0xf57f_f01f, "CLREX");
    assert_eq!(c.hooks.calls, vec![("arm.clrex", vec![1])]);
}

#[test]
fn hints_call_the_runtime_and_sync() {
    for (word, name) in [
        (0xe320_f001u32, Some("arm.yield")),
        (0xe320_f002, Some("arm.wfe")),
        (0xe320_f003, Some("arm.wfi")),
        (0xe320_f004, Some("arm.sev")),
        (0xe320_f000, None),
    ] {
        let mut c = Cpu::new(Mode::Usr);
        let (next, sync) = c.run(word, false);
        assert_eq!(next, PC + 4);
        assert_eq!(sync, name.is_some());
        let want: Vec<(&'static str, Vec<u128>)> = name.map(|n| (n, vec![1])).into_iter().collect();
        assert_eq!(c.hooks.calls, want);
    }
    let mut c = Cpu::new(Mode::Usr);
    c.asm(0x0320_f003, false, "WFIEQ with Z clear");
    assert!(c.hooks.calls.is_empty());
}

#[test]
fn mcrr_and_mrrc_use_a_nine_bit_key() {
    let mut c = Cpu::new(Mode::Svc);
    c.set_r(1, 0x1111_2222);
    c.set_r(2, 0x3333_4444);
    let (_, sync) = c.asm(0xec42_1f32, false, "MCRR p15, 3, r1, r2, c2");
    assert!(sync);
    let key = (1 << 8 | 3 << 4 | 2) as u128;
    assert_eq!(
        c.hooks.calls,
        vec![("arm.cp_write64", vec![key, 0x3333_4444_1111_2222, 1])]
    );
    let mut c = Cpu::new(Mode::Svc);
    c.hooks.read64 = 0xaaaa_bbbb_cccc_dddd;
    c.arm(0xec54_3f12, "MRRC p15, 1, r3, r4, c2");
    assert_eq!((c.r(3), c.r(4)), (0xcccc_dddd, 0xaaaa_bbbb));
    assert_eq!(
        c.hooks.calls,
        vec![("arm.cp_read64", vec![(1 << 8 | 1 << 4 | 2) as u128])]
    );
}

#[test]
fn cps_masks_and_changes_mode_outside_user_mode() {
    let mut c = Cpu::new(Mode::Svc);
    c.set_r(13, 0x5555);
    c.put(Bank::Irq.slot(13).unwrap(), 0x1234);
    let (_, sync) = c.asm(0xf10e_01d2, false, "CPSID aif, #0x12");
    assert!(sync);
    assert_eq!((c.get(regs::I), c.get(regs::F)), (1, 1));
    assert_eq!(c.get(regs::PSR_RSVD) >> 8 & 1, 1);
    assert_eq!(c.get(regs::M), 0x12);
    assert_eq!(c.r(13), 0x1234);
    assert_eq!(c.get(Bank::Svc.slot(13).unwrap()), 0x5555);
    c.asm(0xb662, true, "CPSIE i");
    assert_eq!((c.get(regs::I), c.get(regs::F)), (0, 1));
    let mut c = Cpu::new(Mode::Usr);
    c.arm(0xf10c_00c0, "CPSID if in user mode: nothing");
    assert_eq!(
        (c.get(regs::I), c.get(regs::F), c.get(regs::M)),
        (0, 0, 0x10)
    );
}

#[test]
fn srs_stores_to_the_banked_stack_and_rfe_returns() {
    let mut c = Cpu::new(Mode::Irq);
    c.set_r(14, 0x0010_2000);
    c.put(Mode::Irq.spsr().unwrap(), 0x6000_0030);
    c.put(Bank::Svc.slot(13).unwrap(), MEM + 0x40);
    c.arm(0xf96d_0513, "SRSDB sp!, #0x13");
    assert_eq!(c.mem32(MEM + 0x38), 0x0010_2000);
    assert_eq!(c.mem32(MEM + 0x3c), 0x6000_0030);
    assert_eq!(c.get(Bank::Svc.slot(13).unwrap()), MEM + 0x38);
    let mut c = Cpu::new(Mode::Svc);
    c.set_r(13, MEM + 0x38);
    c.word(MEM + 0x38, 0x0010_2001);
    c.word(MEM + 0x3c, 0x6008_0030);
    let next = c.arm(0xf8bd_0a00, "RFEIA sp!");
    assert_eq!(next, 0x0010_2000);
    assert_eq!(c.get(regs::M), 0x10);
    assert_eq!(c.get(regs::T), 1);
    assert_eq!((c.get(regs::Z), c.get(regs::C)), (1, 1));
    assert_eq!(c.ge(), 0b1000);
    assert_eq!(c.get(Bank::Svc.slot(13).unwrap()), MEM + 0x40);
}

#[test]
fn msr_writes_ge_and_e_and_a_only_when_privileged() {
    let mut c = Cpu::new(Mode::Usr);
    c.set_r(0, 0x000f_0300);
    c.arm(0xe126_f000, "MSR CPSR_xs, r0");
    assert_eq!(c.get(regs::PSR_RSVD) & 0x000f_0300, 0x000f_0200);
    let mut c = Cpu::new(Mode::Svc);
    c.set_r(0, 0x000f_0300);
    c.arm(0xe126_f000, "");
    assert_eq!(c.get(regs::PSR_RSVD) & 0x000f_0300, 0x000f_0300);
    c.arm(0xe166_f000, "MSR SPSR_xs, r0");
    assert_eq!(c.get(Mode::Svc.spsr().unwrap()), 0x000f_0300);
    c.arm(0xe10f_1000, "MRS r1, CPSR");
    assert_eq!(c.r(1), 0x000f_0313);
}

#[test]
fn setend_writes_e_and_v6_word_and_halfword_loads_are_unaligned() {
    let mut c = Cpu::new(Mode::Usr);
    c.arm(0xf101_0200, "SETEND BE");
    assert_eq!(c.get(regs::PSR_RSVD) >> 9 & 1, 1);
    c.asm(0xb650, true, "SETEND LE");
    assert_eq!(c.get(regs::PSR_RSVD) >> 9 & 1, 0);
    c.word(MEM + 0x10, 0x1122_3344);
    c.word(MEM + 0x14, 0x5566_7788);
    c.set_r(1, MEM + 0x11);
    c.arm(0xe591_0000, "LDR r0, [r1]");
    assert_eq!(c.r(0), 0x8811_2233);
    c.arm(0xe1d1_00b0, "LDRH r0, [r1]");
    assert_eq!(c.r(0), 0x2233);
    c.set_r(2, 0xa1b2_c3d4);
    c.set_r(1, MEM + 0x13);
    c.arm(0xe581_2000, "STR r2, [r1]");
    assert_eq!(
        (c.mem32(MEM + 0x10), c.mem32(MEM + 0x14)),
        (0xd422_3344, 0x55a1_b2c3)
    );
}

#[test]
fn bxj_is_bx() {
    let mut c = Cpu::new(Mode::Usr);
    c.set_r(1, 0x0010_3001);
    let next = c.arm(0xe12f_ff21, "BXJ r1");
    assert_eq!((next, c.get(regs::T)), (0x0010_3000, 1));
}

#[test]
fn thumb_movs_imm8_clears_n_whatever_follows_the_halfword() {
    for next in [0x0000_u32, 0x8000, 0xffff] {
        for imm in [0x01_u32, 0x80, 0xff, 0x00] {
            let mut c = Cpu::new(Mode::Usr);
            c.put(regs::N, 1);
            c.put(regs::Z, u32::from(imm != 0));
            let word = next << 16 | 0x2000 | imm;
            c.asm(word, true, "MOVS r0, #imm8");
            assert_eq!(c.r(0), imm, "r0 for {word:#010x}");
            assert_eq!(c.get(regs::N), 0, "N for {word:#010x}");
            assert_eq!(c.get(regs::Z), u32::from(imm == 0), "Z for {word:#010x}");
        }
    }
}
