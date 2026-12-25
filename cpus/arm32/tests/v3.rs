//! The ARMv3 profile (the ARM60 in its 32-bit configuration): the ARMv4T
//! encodings it lacks, the forms it shares with ARMv4T, the ARM6 multiply
//! cycles and the missing Thumb state, on the IR interpreter.

use relift_cpu_arm32::decode::{Encoding, Profile, decode_a32_for, decode_t16_for, forms_for};
use relift_cpu_arm32::lift::{self, Bus, COND_FAIL, LiftError, has_template_for};
use relift_cpu_arm32::regs::{self, Mode};
use relift_ir::interp::{self, FlatMemory, NoIntrinsics, State};
use relift_ir::{Flow, Op, Reg};

const PC: u32 = 0x0000_0100;

/// Words of the ARMv4T encodings ARMv3 does not have: BX, the halfword
/// and signed byte transfers and the long multiplies.
const V4_ONLY: &[(u32, Encoding)] = &[
    (0xe12f_ff10, Encoding::BX_A1),
    (0xe1d1_00b0, Encoding::LDRH_i_A1),
    (0xe191_00b2, Encoding::LDRH_r_A1),
    (0xe1c1_00b0, Encoding::STRH_i_A1),
    (0xe181_00b2, Encoding::STRH_r_A1),
    (0xe1d1_00d0, Encoding::LDRSB_i_A1),
    (0xe191_00d2, Encoding::LDRSB_r_A1),
    (0xe1d1_00f0, Encoding::LDRSH_i_A1),
    (0xe191_00f2, Encoding::LDRSH_r_A1),
    (0xe081_0392, Encoding::UMULL_A1),
    (0xe0a1_0392, Encoding::UMLAL_A1),
    (0xe0c1_0392, Encoding::SMULL_A1),
    (0xe0e1_0392, Encoding::SMLAL_A1),
];

/// Words of encodings both profiles have.
const SHARED: &[(u32, Encoding)] = &[
    (0xe000_0291, Encoding::MUL_A1),
    (0xe020_3291, Encoding::MLA_A1),
    (0xe101_0092, Encoding::SWP_A1),
    (0xe141_0092, Encoding::SWP_A1),
    (0xe10f_0000, Encoding::MRS_A1),
    (0xe14f_0000, Encoding::MRS_A1),
    (0xe129_f001, Encoding::MSR_r_A1),
    (0xe328_f20f, Encoding::MSR_i_A1),
    (0xe8bd_000f, Encoding::LDM_A1),
    (0xe92d_4000, Encoding::STMDB_A1),
    (0xe591_0004, Encoding::LDR_i_A1),
    (0xe5c1_0004, Encoding::STRB_i_A1),
    (0xea00_0010, Encoding::B_A1),
    (0xeb00_0010, Encoding::BL_i_A1),
    (0xef00_0001, Encoding::SVC_A1),
    (0xe081_0002, Encoding::ADD_r_A1),
    (0xe1b0_f00e, Encoding::MOV_r_A1),
];

#[test]
fn v4_only_encodings_are_undefined_on_v3() {
    for &(w, e) in V4_ONLY {
        assert_eq!(
            decode_a32_for(w, Profile::V4t),
            Some(e),
            "{w:#010x} on ARMv4T"
        );
        assert_eq!(decode_a32_for(w, Profile::V3), None, "{w:#010x} on ARMv3");
        assert_eq!(
            lift::lift_for(w, PC, false, Profile::V3).err(),
            Some(LiftError::Unallocated(w))
        );
        assert!(lift::lift_for(w, PC, false, Profile::V4t).is_ok());
    }
}

#[test]
fn shared_encodings_decode_alike() {
    for &(w, e) in SHARED {
        assert_eq!(
            decode_a32_for(w, Profile::V4t),
            Some(e),
            "{w:#010x} on ARMv4T"
        );
        assert_eq!(
            decode_a32_for(w, Profile::V3),
            Some(e),
            "{w:#010x} on ARMv3"
        );
    }
}

#[test]
fn coprocessor_words_are_undefined_on_v3() {
    for w in [0xee01_0f10u32, 0xee11_0f10, 0xed91_0100, 0xee00_0000] {
        assert_eq!(decode_a32_for(w, Profile::V3), None, "{w:#010x}");
    }
}

#[test]
fn v3_has_no_thumb_state() {
    for h in 0..=u16::MAX {
        assert_eq!(decode_t16_for(h, Profile::V3), None, "{h:#06x}");
    }
    assert_eq!(
        lift::lift_for(0x4770, PC, true, Profile::V3).err(),
        Some(LiftError::Unallocated(0x4770))
    );
}

#[test]
fn every_v3_form_is_a_v4t_a32_form_with_a_template() {
    let v4: Vec<Encoding> = forms_for(Profile::V4t).iter().map(|f| f.0).collect();
    let v3 = forms_for(Profile::V3);
    assert!(!v3.is_empty());
    for f in v3 {
        assert!(!f.3, "{} is Thumb", f.0.name());
        assert!(v4.contains(&f.0), "{} is not on ARMv4T", f.0.name());
        assert!(
            has_template_for(f.0, Profile::V3),
            "{} has no template",
            f.0.name()
        );
    }
    let missing: Vec<&str> = forms_for(Profile::V4t)
        .iter()
        .filter(|f| !f.3 && !v3.iter().any(|g| g.0 == f.0))
        .map(|f| f.0.name())
        .collect();
    let mut want: Vec<&str> = V4_ONLY.iter().map(|x| x.1.name()).collect();
    want.sort_unstable();
    want.dedup();
    let mut missing = missing;
    missing.sort_unstable();
    assert_eq!(missing, want);
}

fn writes(block: &relift_ir::Block, r: Reg) -> bool {
    block
        .insts
        .iter()
        .any(|i| matches!(i.op, Op::Set(x, _) if x == r))
}

/// Every shared form lifts to the same IR as on ARMv4T, but for the
/// multiplies (ARM6 cycles) and the CPSR restores (no Thumb bit).
#[test]
fn shared_forms_lift_as_on_v4t() {
    let mut x: u32 = 0x1234_5678;
    let mut compared = 0;
    for f in forms_for(Profile::V3) {
        if matches!(f.0, Encoding::MUL_A1 | Encoding::MLA_A1) {
            continue;
        }
        for _ in 0..64 {
            x ^= x << 13;
            x ^= x >> 17;
            x ^= x << 5;
            let w = f.2 | (x & !f.1);
            if decode_a32_for(w, Profile::V4t) != Some(f.0) {
                continue;
            }
            assert_eq!(decode_a32_for(w, Profile::V3), Some(f.0));
            let a = lift::lift_for(w, PC, false, Profile::V4t);
            let b = lift::lift_for(w, PC, false, Profile::V3);
            match (a, b) {
                (Ok(a), Ok(b)) => {
                    if a.block != b.block {
                        assert!(
                            writes(&a.block, regs::T) && !writes(&b.block, regs::T),
                            "{w:#010x} ({}) differs",
                            f.0.name()
                        );
                    }
                    assert_eq!(a.bus, b.bus, "{w:#010x}");
                    compared += 1;
                }
                (a, b) => assert_eq!(a.err(), b.err(), "{w:#010x}"),
            }
        }
    }
    assert!(compared > 1000, "{compared}");
}

struct Cpu {
    st: State,
    mem: FlatMemory,
}

impl Cpu {
    fn new(mode: Mode) -> Cpu {
        let mut st = State::new(regs::regs().len());
        st.regs[regs::M.index()] = u128::from(mode.bits());
        Cpu {
            st,
            mem: FlatMemory {
                base: 0,
                bytes: vec![0; 0x400],
            },
        }
    }
    fn get(&self, r: Reg) -> u32 {
        self.st.regs[r.index()] as u32
    }
    fn put(&mut self, r: Reg, v: u32) {
        self.st.regs[r.index()] = u128::from(v);
    }
    fn run(&mut self, word: u32, p: Profile) -> (u32, Vec<Bus>) {
        let l = lift::lift_for(word, PC, false, p).expect("lifts");
        let out =
            interp::run(&l.block, &mut self.st, &mut self.mem, &mut NoIntrinsics).expect("runs");
        let next = match out.flow {
            Flow::Trap(COND_FAIL) => PC + 4,
            _ => out.next as u32,
        };
        (next, l.bus)
    }
}

#[test]
fn mul_and_swp_compute_as_on_v4t() {
    let mut c = Cpu::new(Mode::Svc);
    c.put(regs::r(1), 7);
    c.put(regs::r(2), 6);
    c.put(regs::r(3), 100);
    c.run(0xe000_0291, Profile::V3);
    assert_eq!(c.get(regs::r(0)), 42);
    c.run(0xe020_3291, Profile::V3);
    assert_eq!(c.get(regs::r(0)), 142);
    c.mem.bytes[0x200..0x204].copy_from_slice(&0xdead_beefu32.to_le_bytes());
    c.put(regs::r(1), 0x200);
    c.put(regs::r(2), 0x1122_3344);
    c.run(0xe101_0092, Profile::V3);
    assert_eq!(c.get(regs::r(0)), 0xdead_beef);
    assert_eq!(&c.mem.bytes[0x200..0x204], &0x1122_3344u32.to_le_bytes());
}

/// The internal cycles of a MUL with multiplier `rs` (the ARM6 datasheet:
/// 1S + mI, m from the 2-bit Booth multiplier's early termination).
fn booth_m(rs: u32) -> u64 {
    let mut m = 1;
    for k in 1..16 {
        if u64::from(rs) >= 1u64 << (2 * k - 1) {
            m += 1;
        }
    }
    m
}

struct Clock(u64, relift_ir::IoMap);

impl interp::Devices for Clock {
    fn tick(&mut self, cycles: u64) {
        self.0 += cycles;
    }
    fn map(&self) -> &relift_ir::IoMap {
        &self.1
    }
    fn io_read(
        &mut self,
        mem: &mut dyn interp::GuestMemory,
        addr: u64,
        buf: &mut [u8],
    ) -> Result<(), interp::Fault> {
        mem.read(addr, buf)
    }
    fn io_write(
        &mut self,
        mem: &mut dyn interp::GuestMemory,
        addr: u64,
        data: &[u8],
    ) -> Result<(), interp::Fault> {
        mem.write(addr, data)
    }
    fn sync(
        &mut self,
        _state: &mut State,
        _mem: &mut dyn interp::GuestMemory,
        _next: u64,
    ) -> Result<Option<u64>, interp::Error> {
        Ok(None)
    }
}

fn mul_ticks(word: u32, rs: u32, p: Profile) -> u64 {
    let l = lift::lift_for(word, PC, false, p).expect("lifts");
    let mut st = State::new(regs::regs().len());
    st.regs[regs::r(2).index()] = u128::from(rs);
    let mut mem = FlatMemory {
        base: 0,
        bytes: vec![0; 0x10],
    };
    let mut clock = Clock(0, relift_ir::IoMap::memory());
    interp::run_with(&l.block, &mut st, &mut mem, &mut NoIntrinsics, &mut clock).expect("runs");
    clock.0 - 1
}

#[test]
fn multiplies_take_the_arm6_booth_cycles() {
    for rs in [
        0u32,
        1,
        2,
        3,
        7,
        8,
        31,
        32,
        127,
        128,
        0x7fff,
        0x8000,
        0x1fff_ffff,
        0x2000_0000,
        0x7fff_ffff,
        0x8000_0000,
        0xffff_ffff,
    ] {
        assert_eq!(
            mul_ticks(0xe000_0291, rs, Profile::V3),
            booth_m(rs),
            "MUL by {rs:#x}"
        );
        assert_eq!(
            mul_ticks(0xe020_3291, rs, Profile::V3),
            booth_m(rs),
            "MLA by {rs:#x}"
        );
    }
    assert_ne!(
        mul_ticks(0xe000_0291, 0x2000_0000, Profile::V3),
        mul_ticks(0xe000_0291, 0x2000_0000, Profile::V4t)
    );
}

#[test]
fn an_exception_return_stays_in_arm_state() {
    for (p, t) in [(Profile::V3, 0), (Profile::V4t, 1)] {
        let mut c = Cpu::new(Mode::Svc);
        c.put(Mode::Svc.spsr().unwrap(), 0x0000_0030);
        c.put(regs::r(14), 0x0000_0201);
        let (next, _) = c.run(0xe1b0_f00e, p);
        assert_eq!(c.get(regs::T), t, "{p:?}");
        assert_eq!(c.get(regs::M), 0x10, "{p:?}");
        assert_eq!(next, 0x200, "{p:?}");
    }
    let mut c = Cpu::new(Mode::Svc);
    c.put(Mode::Svc.spsr().unwrap(), 0x0000_0030);
    c.put(regs::r(14), 0x0000_0203);
    let (next, _) = c.run(0xe1b0_f00e, Profile::V3);
    assert_eq!((next, c.get(regs::T)), (0x200, 0));
}

#[test]
fn swi_enters_supervisor_mode() {
    let mut c = Cpu::new(Mode::Usr);
    let (next, _) = c.run(0xef00_0001, Profile::V3);
    assert_eq!(next, 0x08);
    assert_eq!(c.get(regs::M), 0x13);
    assert_eq!(c.get(regs::r(14)), PC + 4);
    assert_eq!(c.get(Mode::Svc.spsr().unwrap()), 0x10);
}
