//! The Power Mac profiles: the G3 (PowerPC 750) and the G4 (MPC7400 and
//! MPC7410). Decoding: no paired singles, `dcbz_l` or 64-bit instructions
//! on either, VMX and the data stream hints on the G4 only, and neither
//! the Cell PPE's left and right vector loads nor VMX128. Supervisor state
//! as a Power Mac kernel runs it on the IR interpreter: PVR, the four BAT
//! pairs and the other plain SPRs, the 750CL's SPRs undefined, the 7400's
//! MMCR2, BAMR, MSSCR0 and MSSCR1, VRSAVE, the MSR moves, `rfi`, the
//! segment registers, the floating-point unavailable interrupt, the
//! decrementer and time base through the guest layer, and the cache and
//! TLB instructions.

use relift_cpu_ppc::decode::{DecodeError, Encoding, decode, forms_for};
use relift_cpu_ppc::lift::{FP_UNAVAILABLE, LiftError, Options, SUP, lift_word};
use relift_cpu_ppc::{Profile, regs};
use relift_ir::Flow;
use relift_ir::interp::{self, Error, FlatMemory, Intrinsics, State};

const PC: u64 = 0x0000_3100;

const POWER_MAC: [Profile; 2] = [Profile::G3, Profile::G4];

fn not_on(w: u32, p: Profile) -> bool {
    matches!(decode(w, p), Err(DecodeError::NotOnProfile(..)))
}

#[test]
fn the_profiles_are_32_bit_750_family_cpus() {
    for p in POWER_MAC {
        assert!(!p.is_64(), "{p:?}");
        assert!(!p.mode64(), "{p:?}");
        assert!(!p.has_vmx128(), "{p:?}");
        assert!(!p.has_paired_singles(), "{p:?}");
        assert!(!p.has_vmx_left_right(), "{p:?}");
        assert!(p.has_fp_unavailable(), "{p:?}");
        assert_eq!(p.dcbz_bytes(), 32, "{p:?}");
    }
    assert!(!Profile::G3.has_vmx());
    assert!(Profile::G4.has_vmx());
    assert!(!Profile::G3.has_data_streams());
    assert!(Profile::G4.has_data_streams());
    assert_eq!(Profile::G3.pvr(), Some(0x0008_0202));
    assert_eq!(Profile::G4.pvr(), Some(0x000C_0209));
    for p in [Profile::Gekko, Profile::Broadway] {
        assert!(p.has_paired_singles(), "{p:?}");
        assert!(!p.has_vmx(), "{p:?}");
        assert!(!p.has_data_streams(), "{p:?}");
    }
}

#[test]
fn paired_singles_and_dcbz_l_are_illegal_on_the_power_mac() {
    for w in [
        0x1020_0420,
        0x1022_182a,
        0xe020_0000,
        0xf000_0000,
        0x1000_27ec,
    ] {
        assert!(decode(w, Profile::Gekko).is_ok(), "{w:#010x} on Gekko");
        assert!(not_on(w, Profile::G3), "{w:#010x} on G3");
        if let Ok(e) = decode(w, Profile::G4) {
            let c = relift_cpu_ppc::decode::class(e);
            assert!(c.starts_with("vmx"), "{w:#010x} on G4 is {e:?}");
        }
    }
    assert!(not_on(0xe020_0000, Profile::G4), "psq_l on G4");
    assert!(not_on(0x1000_27ec, Profile::G4), "dcbz_l on G4");
}

#[test]
fn vmx_is_the_g4s_only() {
    for (w, enc) in [
        (0x1022_1800, Encoding::Vaddubm),
        (0x1022_180a, Encoding::Vaddfp),
        (0x7c20_20ce, Encoding::Lvx),
        (0x7c20_21ce, Encoding::Stvx),
        (0x7c20_200e, Encoding::Lvebx),
        (0x1020_0604, Encoding::Mfvscr),
        (0x1000_0e44, Encoding::Mtvscr),
        (0x7c04_2aac, Encoding::Dst),
        (0x7e04_2aac, Encoding::Dst),
        (0x7c04_2aec, Encoding::Dstst),
        (0x7c00_066c, Encoding::Dss),
        (0x7e00_066c, Encoding::Dss),
    ] {
        assert_eq!(decode(w, Profile::G4), Ok(enc), "{w:#010x} on G4");
        assert!(not_on(w, Profile::G3), "{w:#010x} on G3");
    }
    for w in [0x7c20_240e, 0x7c20_244e, 0x7c20_250e, 0x7c20_254e] {
        assert!(decode(w, Profile::CellPpe).is_ok(), "{w:#010x} on Cell");
        assert!(not_on(w, Profile::G4), "{w:#010x} is not AltiVec");
    }
    let vmx128 = forms_for(Profile::Xenon)
        .into_iter()
        .filter(|e| relift_cpu_ppc::decode::class(*e).starts_with("vmx128"))
        .count();
    assert!(vmx128 > 0);
    assert!(
        forms_for(Profile::G4)
            .iter()
            .all(|e| !relift_cpu_ppc::decode::class(*e).starts_with("vmx128")),
        "no VMX128 on G4"
    );
}

#[test]
fn the_g4_is_the_g3_plus_vmx_and_the_stream_hints() {
    let g3 = forms_for(Profile::G3);
    let g4 = forms_for(Profile::G4);
    assert!(g3.iter().all(|e| g4.contains(e)));
    for e in g4.iter().filter(|e| !g3.contains(e)) {
        let c = relift_cpu_ppc::decode::class(*e);
        assert!(c.starts_with("vmx") || c == "stream", "{e:?} is {c}");
    }
    let gekko = forms_for(Profile::Gekko);
    for e in &g3 {
        assert!(gekko.contains(e), "{e:?}: the G3 has nothing Gekko lacks");
    }
}

#[test]
fn the_64_bit_instructions_are_illegal_on_both() {
    for w in [
        0xe864_0000,
        0xf864_0000,
        0x7c63_21d2,
        0x7c63_23d2,
        0x7863_0020,
        0x7c63_07b4,
        0xfc20_102c,
        0xfc20_165c,
    ] {
        assert!(decode(w, Profile::Xenon).is_ok(), "{w:#010x} on Xenon");
        for p in POWER_MAC {
            assert!(not_on(w, p), "{w:#010x} on {p:?}");
        }
    }
    for p in POWER_MAC {
        assert_eq!(
            decode(0x7c00_0400, p),
            Ok(Encoding::Mcrxr),
            "mcrxr on {p:?}"
        );
    }
}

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

    fn run(&mut self, w: u32) -> Result<(u64, Flow), LiftError> {
        let l = lift_word(w, PC, &self.opts)?;
        l.block.verify().expect("verifies");
        let out = interp::run(&l.block, &mut self.st, &mut self.mem, &mut self.rt).expect("runs");
        Ok((out.next, out.flow))
    }
}

fn spr_field(n: u32) -> u32 {
    ((n & 0x1F) << 5 | (n >> 5) & 0x1F) << 11
}

fn mfspr(rt: u32, n: u32) -> u32 {
    31 << 26 | rt << 21 | spr_field(n) | 339 << 1
}

fn mtspr(n: u32, rs: u32) -> u32 {
    31 << 26 | rs << 21 | spr_field(n) | 467 << 1
}

/// The plain SPRs a Power Mac kernel writes and reads back, with their
/// slots: SRR0, SRR1, SPRG0 to SPRG3, DAR, DSISR, SDR1, EAR, IBAT0 to
/// IBAT3, DBAT0 to DBAT3, the performance monitor, DABR, L2CR, ICTC and
/// THRM1 to THRM3 (750 User's Manual table 2-1; MPC7410/MPC7400 User's
/// Manual table 2-1).
const PLAIN: &[(u32, usize)] = &[
    (26, 0),
    (27, 1),
    (272, 2),
    (273, 3),
    (274, 4),
    (275, 5),
    (19, 6),
    (18, 7),
    (25, 8),
    (282, 9),
    (528, 10),
    (529, 11),
    (530, 12),
    (531, 13),
    (532, 14),
    (533, 15),
    (534, 16),
    (535, 17),
    (536, 18),
    (537, 19),
    (538, 20),
    (539, 21),
    (540, 22),
    (541, 23),
    (542, 24),
    (543, 25),
    (952, 45),
    (953, 46),
    (954, 47),
    (955, 48),
    (956, 49),
    (957, 50),
    (958, 51),
    (1013, 59),
    (1017, 60),
    (1019, 61),
    (1020, 62),
    (1021, 63),
    (1022, 64),
];

#[test]
fn a_power_mac_kernels_sprs_round_trip() {
    for p in POWER_MAC {
        for &(n, k) in PLAIN {
            let mut c = Cpu::new(p);
            let v = 0xA5A5_0000 | u64::from(n);
            c.set(regs::gpr(5), v);
            c.run(mtspr(n, 5)).expect("mtspr");
            assert_eq!(c.reg(regs::spr(k)), v, "{p:?}: SPR {n} is slot {k}");
            c.run(mfspr(6, n)).expect("mfspr");
            assert_eq!(c.reg(regs::gpr(6)), v, "{p:?}: SPR {n} reads back");
            assert!(c.rt.calls.is_empty(), "{p:?}: SPR {n} is plain state");
        }
        let mut c = Cpu::new(p);
        c.set(regs::gpr(3), 0xFFFF_FFFF);
        c.run(mtspr(1009, 3)).expect("HID1");
        assert_eq!(c.reg(regs::spr(56)), 0xF800_0000, "{p:?}: HID1");
        c.set(regs::gpr(3), 0x0010_0C00);
        c.run(mtspr(1008, 3)).expect("HID0");
        assert_eq!(c.reg(regs::spr(55)), 0x0010_0400, "{p:?}: HID0");
    }
}

#[test]
fn pvr_reads_each_cpus_value_and_ignores_writes() {
    for (p, pvr) in [(Profile::G3, 0x0008_0202u64), (Profile::G4, 0x000C_0209)] {
        let mut c = Cpu::new(p);
        c.set(regs::gpr(3), 0x1234);
        c.run(mtspr(287, 3)).expect("mtspr PVR");
        c.run(mfspr(4, 287)).expect("mfspr PVR");
        assert_eq!(c.reg(regs::gpr(4)), pvr, "{p:?}");
    }
}

#[test]
fn the_750cls_sprs_are_undefined_on_the_power_mac() {
    for p in POWER_MAC {
        let mut c = Cpu::new(p);
        for n in [
            560u32, 563, 567, 568, 575, 912, 915, 919, 921, 922, 923, 1011,
        ] {
            assert!(
                matches!(c.run(mfspr(3, n)), Err(LiftError::Undefined(_))),
                "{p:?}: mfspr {n}"
            );
            assert!(
                matches!(c.run(mtspr(n, 3)), Err(LiftError::Undefined(_))),
                "{p:?}: mtspr {n}"
            );
        }
        assert!(c.rt.calls.is_empty());
    }
    let mut c = Cpu::new(Profile::Gekko);
    for n in [560u32, 912, 1011] {
        c.run(mfspr(3, n)).expect("the 750CL has them");
    }
}

#[test]
fn the_7400s_own_sprs_are_the_g4s() {
    for (n, k) in [(944u32, 26usize), (951, 27), (1014, 28), (1015, 29)] {
        let mut c = Cpu::new(Profile::G4);
        let v = 0x5A5A_0000 | u64::from(n);
        c.set(regs::gpr(5), v);
        c.run(mtspr(n, 5)).expect("mtspr");
        assert_eq!(c.reg(regs::spr(k)), v, "SPR {n} is slot {k}");
        c.run(mfspr(6, n)).expect("mfspr");
        assert_eq!(c.reg(regs::gpr(6)), v, "SPR {n} reads back");
        let mut g3 = Cpu::new(Profile::G3);
        assert!(g3.run(mfspr(6, n)).is_err(), "SPR {n} on G3");
    }
    let mut c = Cpu::new(Profile::G4);
    c.set(regs::spr(26), 0x1111);
    c.set(regs::spr(27), 0x2222);
    c.set(regs::gpr(3), 0xFFFF);
    for (u, want) in [(928u32, 0x1111u64), (935, 0x2222)] {
        c.run(mtspr(u, 3)).expect("user alias write is dropped");
        c.run(mfspr(4, u)).expect("user alias read");
        assert_eq!(c.reg(regs::gpr(4)), want, "SPR {u}");
    }
}

#[test]
fn vrsave_is_the_g4s() {
    let mut c = Cpu::new(Profile::G4);
    c.opts.supervisor = false;
    c.set(regs::gpr(3), 0xFFFF_0000);
    c.run(mtspr(256, 3)).expect("mtvrsave");
    assert_eq!(c.reg(regs::VRSAVE), 0xFFFF_0000);
    c.run(mfspr(4, 256)).expect("mfvrsave");
    assert_eq!(c.reg(regs::gpr(4)), 0xFFFF_0000);
    let mut g3 = Cpu::new(Profile::G3);
    g3.opts.supervisor = false;
    assert!(g3.run(mfspr(4, 256)).is_err());
}

#[test]
fn msr_rfi_and_segment_registers_work_on_both() {
    for p in POWER_MAC {
        let mut c = Cpu::new(p);
        c.set(regs::gpr(3), 0x0200_9032);
        c.run(0x7C60_0124).expect("mtmsr");
        assert_eq!(c.reg(regs::MSR), 0x0200_9032, "{p:?}");
        c.run(0x7C80_00A6).expect("mfmsr r4");
        assert_eq!(c.reg(regs::gpr(4)), 0x0200_9032, "{p:?}");
        c.set(regs::MSR, 0);
        c.set(regs::spr(1), 0x0200_B032);
        c.set(regs::spr(0), 0x0000_1237);
        let (next, flow) = c.run(0x4C00_0064).expect("rfi");
        assert_eq!(next, 0x1234, "{p:?}");
        assert_eq!(flow, Flow::Jump);
        assert_eq!(c.reg(regs::MSR), 0x0200_B032, "{p:?}: MSR[VEC] restored");
        for sr in 0..16u32 {
            c.set(regs::gpr(3), 0x2000_0000 | u64::from(sr));
            c.set(regs::gpr(5), u64::from(sr) << 28);
            c.run(31 << 26 | 3 << 21 | 5 << 11 | 242 << 1)
                .expect("mtsrin");
            c.run(31 << 26 | 4 << 21 | sr << 16 | 595 << 1)
                .expect("mfsr");
            assert_eq!(c.reg(regs::gpr(4)), 0x2000_0000 | u64::from(sr));
        }
    }
}

#[test]
fn fp_unavailable_traps_on_both() {
    for p in POWER_MAC {
        let mut c = Cpu::new(p);
        c.set(regs::MSR, 0x0000_9032 & !0x2000);
        assert_eq!(
            c.run(0xfc20_0090),
            Ok((PC, Flow::Trap(FP_UNAVAILABLE))),
            "{p:?}: fmr f1,f0"
        );
        c.set(regs::MSR, 0x0000_B032);
        assert_eq!(c.run(0xfc20_0090), Ok((PC + 4, Flow::Jump)), "{p:?}");
    }
}

#[test]
fn decrementer_and_time_base_go_to_the_guest_layer() {
    for p in POWER_MAC {
        let mut c = Cpu::new(p);
        c.rt.reply = 0x1234_5678;
        c.run(mfspr(3, 22)).expect("mfdec");
        assert_eq!(c.reg(regs::gpr(3)), 0x1234_5678, "{p:?}");
        c.set(regs::gpr(4), 0x0000_0010);
        for n in [22u32, 284, 285] {
            c.run(mtspr(n, 4)).expect("a write");
        }
        assert_eq!(
            c.rt.calls,
            [(0, 0, 1), (1, 0x10, 1), (2, 0x10, 1), (3, 0x10, 1)],
            "{p:?}"
        );
    }
}

#[test]
fn cache_tlb_and_stream_instructions_touch_nothing() {
    for p in POWER_MAC {
        let mut c = Cpu::new(p);
        c.mem.bytes[0x2000..0x2100].fill(0xAA);
        c.set(regs::gpr(4), 0x2040);
        c.set(regs::gpr(5), 0x0102_0304);
        let mut words = vec![
            0x7C00_23AC,
            0x7C00_2264,
            0x7C00_046C,
            0x7C00_04AC,
            0x4C00_012C,
            0x7C00_06AC,
        ];
        if p.has_data_streams() {
            words.extend([0x7c04_2aac, 0x7e04_2aec, 0x7c00_066c, 0x7e00_066c]);
        }
        for w in words {
            assert_eq!(c.run(w).expect("runs"), (PC + 4, Flow::Jump), "{w:#010x}");
        }
        assert!(c.mem.bytes[0x2000..0x2100].iter().all(|b| *b == 0xAA));
        assert!(c.rt.calls.is_empty());
        c.run(0x7C00_27EC).expect("dcbz 0,r4");
        assert!(c.mem.bytes[0x2040..0x2060].iter().all(|b| *b == 0), "{p:?}");
        assert_eq!(c.mem.bytes[0x2060], 0xAA, "{p:?}: a 32-byte line");
    }
}
