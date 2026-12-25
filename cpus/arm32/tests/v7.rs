//! The ARMv7 templates on the IR interpreter: every new class lifts, the
//! Thumb-2 driver gives the instruction length and the IT state, an
//! instruction in an IT block takes the block's condition, 16-bit forms in
//! an IT block keep the flags, and the table branches and barriers.
//! `tests/qemu/v7.py` checks the user-mode classes against qemu-arm.

use relift_cpu_arm32::decode::{
    Encoding, Profile, decode_a32_for, decode_t16_for, decode_t32_for, forms_for,
};
use relift_cpu_arm32::lift::t32::{self, TableBranch};
use relift_cpu_arm32::lift::{self, COND_FAIL, LiftError, VecMode};
use relift_cpu_arm32::regs::{self, Mode};
use relift_ir::interp::{self, Error, FlatMemory, Intrinsics, State};
use relift_ir::{Flow, Op, Order, Reg};

const PC: u32 = 0x0010_0100;
const MEM: u32 = 0x0800_0000;

struct NoHooks;

impl Intrinsics for NoHooks {
    fn call(&mut self, _: &'static str, _: &[u128]) -> Result<u128, Error> {
        Ok(0)
    }
}

struct Cpu {
    st: State,
    mem: FlatMemory,
}

impl Cpu {
    fn new() -> Cpu {
        let mut st = State::new(regs::regs_v6k().len());
        st.regs[regs::M.index()] = u128::from(Mode::Usr.bits());
        Cpu {
            st,
            mem: FlatMemory {
                base: u64::from(MEM),
                bytes: vec![0; 0x100],
            },
        }
    }
    fn r(&self, n: u32) -> u32 {
        self.st.regs[regs::r(n).index()] as u32
    }
    fn set_r(&mut self, n: u32, v: u32) {
        self.st.regs[regs::r(n).index()] = u128::from(v);
    }
    fn flag(&self, r: Reg) -> u32 {
        self.st.regs[r.index()] as u32
    }
    fn set_flag(&mut self, r: Reg, v: u32) {
        self.st.regs[r.index()] = u128::from(v);
    }
    /// Runs one A32 instruction; gives the next PC.
    fn arm(&mut self, word: u32) -> u32 {
        let l = lift::lift_for(word, PC, false, Profile::V7).expect("lifts");
        let out = interp::run(&l.block, &mut self.st, &mut self.mem, &mut NoHooks).expect("runs");
        match out.flow {
            Flow::Trap(COND_FAIL) => PC + 4,
            _ => out.next as u32,
        }
    }
    /// Runs one Thumb instruction (`hw1` first) in IT state `it`; gives the
    /// next PC, the length and the next IT state.
    fn thumb(&mut self, hw1: u16, hw2: u16, it: u8) -> (u32, u32, u8) {
        let word = u32::from(hw1) | u32::from(hw2) << 16;
        let l = t32::lift_thumb(word, PC, Profile::V7, VecMode::SCALAR, it).expect("lifts");
        let out =
            interp::run(&l.lifted.block, &mut self.st, &mut self.mem, &mut NoHooks).expect("runs");
        let next = match out.flow {
            Flow::Trap(COND_FAIL) => PC + l.len,
            _ => out.next as u32,
        };
        (next, l.len, l.it_next)
    }
}

#[test]
fn every_v7_class_lifts() {
    let v6: Vec<Encoding> = forms_for(Profile::V6k).iter().map(|f| f.0).collect();
    let mut new = 0;
    let mut wide = 0;
    for &(enc, mask, value, thumb, group) in forms_for(Profile::V7) {
        if v6.contains(&enc) {
            continue;
        }
        new += 1;
        let word = value & mask;
        let decoded = if group == "__DecodeT32" {
            wide += 1;
            decode_t32_for(word, Profile::V7)
        } else if thumb {
            decode_t16_for(word as u16, Profile::V7)
        } else {
            decode_a32_for(word, Profile::V7)
        };
        assert!(decoded.is_some(), "{} decodes", enc.name());
        let r = if group == "__DecodeT32" {
            let w = word >> 16 | (word & 0xffff) << 16;
            t32::lift_thumb(w, PC, Profile::V7, VecMode::SCALAR, 0).map(|_| ())
        } else {
            lift::lift_for(word, PC, thumb, Profile::V7).map(|_| ())
        };
        match r {
            Ok(()) | Err(LiftError::Unpredictable(_) | LiftError::Undefined(_)) => {}
            Err(e) => panic!("{}: {e}", enc.name()),
        }
    }
    assert!(wide > 150, "{wide} T32 encodings");
    assert!(new > wide);
}

#[test]
fn movw_movt_and_the_bitfields() {
    let mut c = Cpu::new();
    c.arm(0xe301_1234);
    c.arm(0xe345_1678);
    assert_eq!(c.r(1), 0x5678_1234);
    c.set_r(2, 0xffff_ffff);
    c.arm(0xe7c8_2291);
    assert_eq!(c.r(2), 0xffff_fe9f);
    c.arm(0xe7df_2a1f);
    assert_eq!(c.r(2), 0x000f_fe9f);
    c.set_r(3, 0x0000_f000);
    c.arm(0xe7a3_4653);
    assert_eq!(c.r(4), 0xffff_ffff);
    c.arm(0xe7e3_4653);
    assert_eq!(c.r(4), 0xf);
    c.set_r(5, 1);
    c.arm(0xe6ff_6f35);
    assert_eq!(c.r(6), 0x8000_0000);
}

#[test]
fn barriers_are_fences() {
    for w in [0xf57f_f05f_u32, 0xf57f_f04f, 0xf57f_f06f] {
        let l = lift::lift_for(w, PC, false, Profile::V7).expect("lifts");
        assert!(
            l.block
                .insts
                .iter()
                .any(|i| matches!(i.op, Op::Fence(Order::SeqCst)))
        );
    }
}

#[test]
fn thumb2_lengths_and_it_state() {
    let mut c = Cpu::new();
    let (next, len, it) = c.thumb(0xbf0c, 0, 0);
    assert_eq!((next, len, it), (PC + 2, 2, 0x0c));
    assert_eq!(t32::advance(0x0c), 0x18);
    assert_eq!(t32::advance(0x18), 0);
    c.set_r(1, 7);
    let (next, len, _) = c.thumb(0xf241, 0x2034, 0);
    assert_eq!((next, len), (PC + 4, 4));
    assert_eq!(c.r(0), 0x1234);
}

#[test]
fn it_blocks_take_the_condition_and_keep_the_flags() {
    let mut c = Cpu::new();
    c.set_flag(regs::Z, 1);
    c.set_r(0, 5);
    c.thumb(0x3001, 0, 0x08);
    assert_eq!(c.r(0), 6);
    assert_eq!(c.flag(regs::Z), 1, "ADDS in an IT block sets no flags");
    let (next, _, _) = c.thumb(0x3001, 0, 0x18);
    assert_eq!(next, PC + 2);
    assert_eq!(c.r(0), 6, "NE fails with Z set");
    c.thumb(0x3001, 0, 0);
    assert_eq!(c.flag(regs::Z), 0, "ADDS outside an IT block sets them");
}

#[test]
fn table_branches_and_cbz() {
    assert_eq!(
        t32::table_branch(0xe8df_f011, Profile::V7),
        Some(TableBranch {
            rn: 15,
            rm: 1,
            half: true
        })
    );
    assert_eq!(t32::table_branch(0xe8df_f001, Profile::V6k), None);
    let mut c = Cpu::new();
    c.set_r(2, 0);
    let (next, _, _) = c.thumb(0xb112, 0, 0);
    assert_eq!(next, PC + 4 + 4);
    c.set_r(2, 1);
    let (next, _, _) = c.thumb(0xb112, 0, 0);
    assert_eq!(next, PC + 2);
}

#[test]
fn earlier_profiles_have_no_t32() {
    assert_eq!(decode_t32_for(0xf241_2034, Profile::V6k), None);
    assert_eq!(decode_a32_for(0xe301_1234, Profile::V6k), None);
}
