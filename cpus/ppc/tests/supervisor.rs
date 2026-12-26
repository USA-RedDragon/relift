//! The 750's supervisor instructions (`sail/system.sail`) on the IR
//! interpreter: undefined for user programs, and for a privileged guest
//! the MSR, `rfi`, the segment registers, every plain SPR slot, the
//! Dolphin-defined quirks of the SPRs that have them, the operations that go
//! to the guest layer (`ppc.sup`), `dcbz_l` and its interrupts, and the
//! cache and TLB instructions.

use relift_cpu_ppc::lift::{ALIGNMENT, ILLEGAL, LiftError, Options, SUP, lift_word};
use relift_cpu_ppc::{Profile, regs};
use relift_ir::Flow;
use relift_ir::interp::{self, Error, FlatMemory, Intrinsics, State};

const PC: u64 = 0x8000_3100;

/// The guest layer as the tests give it: records each `ppc.sup` call and
/// answers reads with `reply`.
#[derive(Default)]
struct Rt {
    calls: Vec<(u32, u64, u32)>,
    reply: u64,
}

impl Intrinsics for Rt {
    fn call(&mut self, name: &'static str, a: &[u128]) -> Result<u128, Error> {
        match name {
            SUP => {
                self.calls.push((a[0] as u32, a[1] as u64, a[2] as u32));
                Ok(u128::from(self.reply))
            }
            relift_cpu_ppc::lift::TIME_BASE => Ok(0x1122_3344_5566_7788),
            _ => Err(Error::UnknownIntrinsic(name)),
        }
    }
}

struct Cpu {
    st: State,
    mem: FlatMemory,
    rt: Rt,
    opts: Options,
}

impl Cpu {
    fn new(profile: Profile) -> Cpu {
        Cpu {
            st: State::new(regs::regs().len()),
            mem: FlatMemory {
                base: 0,
                bytes: vec![0; 0x1_0000],
            },
            rt: Rt::default(),
            opts: Options {
                supervisor: true,
                ..Options::new(profile)
            },
        }
    }

    fn reg(&self, r: relift_ir::Reg) -> u64 {
        self.st.regs[r.index()] as u64
    }

    fn set(&mut self, r: relift_ir::Reg, v: u64) {
        self.st.regs[r.index()] = u128::from(v);
    }

    /// Runs one word at `PC`; gives the next address and the flow.
    fn run(&mut self, w: u32) -> Result<(u64, Flow), LiftError> {
        let l = lift_word(w, PC, &self.opts)?;
        l.block.verify().expect("verifies");
        let out = interp::run(&l.block, &mut self.st, &mut self.mem, &mut self.rt).expect("runs");
        Ok((out.next, out.flow))
    }
}

/// A context switch leaves the old owner's FPRs live but clears MSR[FP].
/// Even a store must fault before it can leak those registers to memory.
#[test]
fn gekko_fp_unavailable_precedes_register_and_memory_effects() {
    let mut c = Cpu::new(Profile::Gekko);
    c.set(regs::fpr(0), 1.0f64.to_bits());
    c.set(regs::ps1(0), 2.0f64.to_bits());
    c.set(regs::MSR, 0x8032);
    for word in [
        0xfc20_0090, // fmr f1,f0
        0xc020_0000, // lfs f1,0(0)
        0xd000_0000, // stfs f0,0(0)
        0x1020_0420, // ps_merge00 f1,f0,f0
        0xe020_0000, // psq_l f1,0(0),0,0
        0xf000_0000, // psq_st f0,0(0),0,0
        0xfc00_048e, // mffs f0
    ] {
        assert_eq!(c.run(word), Ok((PC, Flow::Trap(0x800))), "{word:#x}");
        assert_eq!(c.reg(regs::fpr(1)), 0);
        assert_eq!(c.reg(regs::ps1(1)), 0);
        assert_eq!(&c.mem.bytes[..8], &[0; 8]);
    }
    c.set(regs::MSR, 0xa032);
    assert_eq!(c.run(0x1020_0420), Ok((PC + 4, Flow::Jump)));
    assert_eq!(c.reg(regs::fpr(1)), 1.0f64.to_bits());
    assert_eq!(c.reg(regs::ps1(1)), 1.0f64.to_bits());
}

#[test]
fn broadway_lazy_fp_switch_retries_the_interrupted_store() {
    let mut c = Cpu::new(Profile::Broadway);
    c.set(regs::MSR, 0xb032);
    c.mem.bytes[..4].copy_from_slice(&f32::MAX.to_be_bytes());
    assert_eq!(c.run(0xc020_0000), Ok((PC + 4, Flow::Jump)));
    let saved = c.reg(regs::fpr(1));
    c.set(regs::fpr(1), 0.125f64.to_bits());
    c.set(regs::MSR, 0x9032);
    let store = 0xd020_0004;
    assert_eq!(c.run(store), Ok((PC, Flow::Trap(0x800))));
    assert_eq!(&c.mem.bytes[4..8], &[0; 4]);
    c.set(regs::fpr(1), saved);
    c.set(regs::MSR, 0xb032);
    assert_eq!(c.run(store), Ok((PC + 4, Flow::Jump)));
    assert_eq!(&c.mem.bytes[4..8], &f32::MAX.to_be_bytes());
}

/// The SPR field of mtspr and mfspr: the number's two halves swapped.
fn spr_field(n: u32) -> u32 {
    ((n & 0x1F) << 5 | (n >> 5) & 0x1F) << 11
}

fn mfspr(rt: u32, n: u32) -> u32 {
    31 << 26 | rt << 21 | spr_field(n) | 339 << 1
}

fn mtspr(n: u32, rs: u32) -> u32 {
    31 << 26 | rs << 21 | spr_field(n) | 467 << 1
}

const MFMSR_R3: u32 = 0x7C60_00A6;
const MTMSR_R3: u32 = 0x7C60_0124;
const RFI: u32 = 0x4C00_0064;

/// Every plain slot, by its SPR number, in the order of `regs::spr`.
const PLAIN: &[u32] = &[
    26, 27, 272, 273, 274, 275, 19, 18, 25, 282, 528, 529, 530, 531, 532, 533, 534, 535, 536, 537,
    538, 539, 540, 541, 542, 543, 560, 561, 562, 563, 564, 565, 566, 567, 568, 569, 570, 571, 572,
    573, 574, 575, 921, 922, 923, 952, 953, 954, 955, 956, 957, 958, 936, 939, 940, 1008, 1009,
    1010, 1011, 1013, 1017, 1019, 1020, 1021, 1022, 280, 943, 959,
];

#[test]
fn user_programs_have_no_supervisor_instructions() {
    let mut c = Cpu::new(Profile::Gekko);
    c.opts.supervisor = false;
    for w in [
        MFMSR_R3,
        MTMSR_R3,
        RFI,
        mfspr(3, 26),
        mtspr(1008, 3),
        0x7C00_03AC, // dcbi 0, 0
        0x7C00_0264, // tlbie 0
        0x7C00_046C, // tlbsync
        0x7C60_04A6, // mfsr r3, 0
    ] {
        assert!(
            matches!(c.run(w), Err(LiftError::Undefined(_))),
            "{w:#010x} is undefined in user mode"
        );
    }
    c.run(0x7C00_27AC)
        .expect("icbi 0, r4 is a user instruction");
    assert!(c.rt.calls.is_empty(), "a user icbi goes to no hook");
}

#[test]
fn xenon_has_none_of_them() {
    let mut c = Cpu::new(Profile::Xenon);
    for w in [MFMSR_R3, MTMSR_R3, RFI] {
        assert!(c.run(w).is_err(), "{w:#010x}");
    }
}

#[test]
fn mtmsr_and_mfmsr_move_all_32_bits() {
    let mut c = Cpu::new(Profile::Gekko);
    c.set(regs::gpr(3), 0xDEAD_BEEF);
    c.run(MTMSR_R3).expect("mtmsr");
    assert_eq!(c.reg(regs::MSR), 0xDEAD_BEEF);
    c.set(regs::gpr(3), 0);
    c.run(MFMSR_R3).expect("mfmsr");
    assert_eq!(c.reg(regs::gpr(3)), 0xDEAD_BEEF);
}

#[test]
fn rfi_restores_dolphins_msr_bits_and_returns_to_srr0() {
    // (MSR before, SRR1, MSR after): bits 0x87C0FFFF from SRR1 (Dolphin; the
    // manual names 0x87C0FF73), the rest kept, MSR[13] (0x40000) cleared.
    for (msr, srr1, want) in [
        (0u64, 0xFFFF_FFFFu64, 0x87C0_FFFFu64 & !0x4_0000),
        (0xFFFF_FFFF, 0, 0x783F_0000 & !0x4_0000),
        (0x0004_0000, 0x0000_8032, 0x0000_8032),
        (0, 0x0000_008C, 0x0000_008C),
    ] {
        let mut c = Cpu::new(Profile::Gekko);
        c.set(regs::MSR, msr);
        c.set(regs::spr(1), srr1);
        c.set(regs::spr(0), 0x8000_1237);
        let (next, flow) = c.run(RFI).expect("rfi");
        assert_eq!(c.reg(regs::MSR), want, "MSR {msr:#x}, SRR1 {srr1:#x}");
        assert_eq!(next, 0x8000_1234, "SRR0 with its low two bits clear");
        assert_eq!(flow, Flow::Jump);
    }
}

#[test]
fn segment_registers_hold_what_mtsr_writes() {
    let mut c = Cpu::new(Profile::Gekko);
    for sr in 0..16u32 {
        c.set(regs::gpr(3), 0x8000_0000 | u64::from(sr));
        c.run(31 << 26 | 3 << 21 | sr << 16 | 210 << 1)
            .expect("mtsr");
    }
    for sr in 0..16u32 {
        c.run(31 << 26 | 4 << 21 | sr << 16 | 595 << 1)
            .expect("mfsr");
        assert_eq!(c.reg(regs::gpr(4)), 0x8000_0000 | u64::from(sr));
        assert_eq!(c.reg(regs::sr(sr as u8)), 0x8000_0000 | u64::from(sr));
    }
    // mtsrin and mfsrin take the register from the top four bits of rB.
    for sr in 0..16u32 {
        c.set(regs::gpr(3), 0x4000_0000 | u64::from(sr));
        c.set(regs::gpr(5), u64::from(sr) << 28 | 0x0123_4567);
        c.run(31 << 26 | 3 << 21 | 5 << 11 | 242 << 1)
            .expect("mtsrin");
    }
    for sr in 0..16u32 {
        assert_eq!(c.reg(regs::sr(sr as u8)), 0x4000_0000 | u64::from(sr));
        c.set(regs::gpr(5), u64::from(sr) << 28);
        c.run(31 << 26 | 4 << 21 | 5 << 11 | 659 << 1)
            .expect("mfsrin");
        assert_eq!(c.reg(regs::gpr(4)), 0x4000_0000 | u64::from(sr));
    }
}

/// The SPRs whose write or read the hardware (by Dolphin) changes.
fn quirky(n: u32) -> bool {
    matches!(n, 923 | 921 | 1008 | 1009 | 1010)
}

#[test]
fn every_plain_spr_slot_round_trips() {
    assert_eq!(PLAIN.len(), regs::SPRS);
    for (k, &n) in PLAIN.iter().enumerate() {
        if quirky(n) {
            continue;
        }
        for p in [Profile::Gekko, Profile::Broadway] {
            let mut c = Cpu::new(p);
            let v = 0xA5A5_0000 | u64::from(n);
            c.set(regs::gpr(5), v);
            c.run(mtspr(n, 5)).expect("mtspr");
            assert_eq!(c.reg(regs::spr(k)), v, "SPR {n} is slot {k}");
            c.run(mfspr(6, n)).expect("mfspr");
            assert_eq!(c.reg(regs::gpr(6)), v, "SPR {n} reads back");
            assert!(c.rt.calls.is_empty(), "SPR {n} is plain state");
        }
    }
}

#[test]
fn compatibility_sprs_start_at_zero_and_store_independently() {
    let ids = [280, 943, 959];
    for p in [Profile::Gekko, Profile::Broadway] {
        let mut c = Cpu::new(p);
        for n in ids {
            c.run(mfspr(6, n)).expect("read compatibility SPR");
            assert_eq!(c.reg(regs::gpr(6)), 0, "SPR {n} at reset");
            c.set(regs::gpr(5), u64::from(n));
            c.run(mtspr(n, 5)).expect("write compatibility SPR");
        }
        for n in ids {
            c.run(mfspr(6, n)).expect("read written compatibility SPR");
            assert_eq!(c.reg(regs::gpr(6)), u64::from(n), "SPR {n} readback");
        }
        assert!(c.rt.calls.is_empty());
    }
}

#[test]
fn an_spr_the_750_lacks_is_undefined() {
    let mut c = Cpu::new(Profile::Gekko);
    for n in [0u32, 2, 100, 300, 1000, 1023] {
        assert!(c.run(mfspr(3, n)).is_err(), "mfspr {n}");
        assert!(c.run(mtspr(n, 3)).is_err(), "mtspr {n}");
    }
}

#[test]
fn spr_quirks_follow_the_reference_interpreter() {
    // PVR: read-only, per CPU.
    for (p, pvr) in [
        (Profile::Gekko, 0x0008_3214u64),
        (Profile::Broadway, 0x0008_7102),
    ] {
        let mut c = Cpu::new(p);
        c.set(regs::gpr(3), 0x1234);
        c.run(mtspr(287, 3)).expect("mtspr PVR");
        c.run(mfspr(4, 287)).expect("mfspr PVR");
        assert_eq!(c.reg(regs::gpr(4)), pvr, "{p:?}");
    }
    let mut c = Cpu::new(Profile::Gekko);
    // HID1 keeps bits 0xF8000000.
    c.set(regs::gpr(3), 0xFFFF_FFFF);
    c.run(mtspr(1009, 3)).expect("HID1");
    assert_eq!(c.reg(regs::spr(56)), 0xF800_0000);
    // HID2 takes 0xF0FF0000 and keeps DMAQL.
    c.set(regs::HID2, 0x0A00_0000);
    c.set(regs::gpr(3), 0xFFFF_FFFF);
    c.run(mtspr(920, 3)).expect("HID2");
    assert_eq!(c.reg(regs::HID2), 0xFAFF_0000);
    // HID0[ICFI] reads back 0 and invalidates the instruction cache.
    c.set(regs::gpr(3), 0x0010_0C00);
    c.run(mtspr(1008, 3)).expect("HID0");
    assert_eq!(c.reg(regs::spr(55)), 0x0010_0400);
    assert_eq!(c.rt.calls.pop(), Some((8, 0, 1)));
    c.set(regs::gpr(3), 0x0010_0400);
    c.run(mtspr(1008, 3)).expect("HID0 without ICFI");
    assert_eq!(
        c.rt.calls.pop(),
        Some((8, 0, 0)),
        "the hook runs only when ICFI is set"
    );
    // IABR reads back with bit 0 clear.
    c.set(regs::gpr(3), 0x8000_1003);
    c.run(mtspr(1010, 3)).expect("IABR");
    c.run(mfspr(4, 1010)).expect("IABR read");
    assert_eq!(c.reg(regs::gpr(4)), 0x8000_1002);
    // UPMC1 to UPMC4 read PMC1 to PMC4, and writes to them are dropped.
    for (u, pmc) in [(937u32, 953u32), (938, 954), (941, 957), (942, 958)] {
        c.set(regs::gpr(3), u64::from(pmc) * 3);
        c.run(mtspr(pmc, 3)).expect("PMC");
        c.set(regs::gpr(3), 7);
        c.run(mtspr(u, 3)).expect("UPMC write");
        c.run(mfspr(4, u)).expect("UPMC read");
        assert_eq!(c.reg(regs::gpr(4)), u64::from(pmc) * 3, "UPMC {u}");
    }
    assert!(
        c.run(mtspr(268, 3)).is_err(),
        "TBL by its read number is not writable"
    );
}

#[test]
fn hid2_requires_paired_singles() {
    for p in [Profile::G3, Profile::G4] {
        let mut c = Cpu::new(p);
        let read = c.run(mfspr(4, 920)).is_ok();
        let write = c.run(mtspr(920, 3)).is_ok();
        assert_eq!((read, write), (false, false), "{p:?}: HID2");
    }
    for p in [Profile::Gekko, Profile::Broadway] {
        let mut c = Cpu::new(p);
        c.set(regs::gpr(3), 0xF0FF_0000);
        c.run(mtspr(920, 3)).expect("mtspr HID2");
        c.run(mfspr(4, 920)).expect("mfspr HID2");
        assert_eq!(c.reg(regs::gpr(4)), 0xF0FF_0000, "{p:?}: HID2");
    }
}

/// The Power Mac profiles read their own PVR and lack the 750CL's SPRs
/// (`tests/g3g4.rs` checks the rest).
#[test]
fn spr_quirks_of_the_power_mac_profiles() {
    for (p, pvr) in [(Profile::G3, 0x0008_0202u64), (Profile::G4, 0x000C_0209)] {
        let mut c = Cpu::new(p);
        c.run(mfspr(4, 287)).expect("mfspr PVR");
        assert_eq!(c.reg(regs::gpr(4)), pvr, "{p:?}");
        for n in [560u32, 575, 1011] {
            assert!(c.run(mfspr(3, n)).is_err(), "{p:?}: SPR {n}");
        }
    }
}

#[test]
fn run_time_state_goes_to_the_guest_layer() {
    let mut c = Cpu::new(Profile::Gekko);
    c.rt.reply = 0x1234_5678;
    c.run(mfspr(3, 22)).expect("mfdec");
    assert_eq!(c.reg(regs::gpr(3)), 0x1234_5678);
    c.set(regs::gpr(4), 0x8000_0010);
    for n in [22u32, 284, 285] {
        c.run(mtspr(n, 4)).expect("a write");
    }
    c.set(regs::spr(42), 0x0C00_8000);
    c.rt.reply = 0x0C00_8001;
    c.run(mfspr(5, 921)).expect("WPAR read");
    assert_eq!(c.reg(regs::gpr(5)), 0x0C00_8001);
    c.run(mtspr(921, 4)).expect("WPAR write");
    assert_eq!(c.reg(regs::spr(42)), 0x8000_0010);
    c.set(regs::spr(43), 0x8100_0001);
    c.set(regs::gpr(4), 0xE000_0012);
    c.run(mtspr(923, 4)).expect("DMAL");
    assert_eq!(c.reg(regs::spr(44)), 0xE000_0010, "DMA_T reads back clear");
    c.set(regs::gpr(4), 0x8000_1000);
    c.run(0x7C00_27AC).expect("icbi 0, r4");
    let ops: Vec<(u32, u64, u32)> = c.rt.calls.clone();
    assert_eq!(
        ops,
        [
            (0, 0, 1),
            (1, 0x8000_0010, 1),
            (2, 0x8000_0010, 1),
            (3, 0x8000_0010, 1),
            (4, 0x0C00_8000, 1),
            (5, 0x8000_0010, 1),
            (6, 0x8100_0001_E000_0012, 1),
            (7, 0x8000_1000, 1),
        ]
    );
    c.run(mfspr(6, 268)).expect("mftb by mfspr");
    assert_eq!(c.reg(regs::gpr(6)), 0x5566_7788);
}

#[test]
fn dcbz_l_zeroes_a_line_or_raises_its_interrupts() {
    let dcbz_l = 0x1000_27EC; // dcbz_l 0, r4
    let mut c = Cpu::new(Profile::Gekko);
    c.set(regs::gpr(4), 0x2044);
    c.mem.bytes[0x2000..0x2100].fill(0xAA);
    let guard = |c: &mut Cpu| c.run(dcbz_l).expect("dcbz_l");
    assert_eq!(guard(&mut c), (PC, Flow::Trap(ILLEGAL)), "HID2[LCE] clear");
    c.set(regs::HID2, 0x1000_0000);
    assert_eq!(
        guard(&mut c),
        (PC, Flow::Trap(ALIGNMENT)),
        "HID0[DCE] clear"
    );
    c.set(regs::spr(55), 0x4000);
    assert_eq!(guard(&mut c), (PC + 4, Flow::Jump));
    assert!(c.mem.bytes[0x2040..0x2060].iter().all(|b| *b == 0));
    assert_eq!(c.mem.bytes[0x203F], 0xAA);
    assert_eq!(c.mem.bytes[0x2060], 0xAA);
    let mut x = Cpu::new(Profile::Xenon);
    assert!(x.run(dcbz_l).is_err(), "opcode 4 is VMX on Xenon");
}

#[test]
fn cache_and_tlb_instructions_touch_nothing() {
    let mut c = Cpu::new(Profile::Gekko);
    c.mem.bytes[0x2000..0x2100].fill(0xAA);
    c.set(regs::gpr(4), 0x2040);
    for w in [0x7C00_23AC, 0x7C00_2264, 0x7C00_046C] {
        assert_eq!(c.run(w).expect("runs"), (PC + 4, Flow::Jump), "{w:#010x}");
    }
    assert!(c.mem.bytes[0x2000..0x2100].iter().all(|b| *b == 0xAA));
    assert!(c.rt.calls.is_empty());
}
