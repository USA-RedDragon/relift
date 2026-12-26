//! The XScale profile: the iWMMXt and DSP encodings decode only on it, the
//! other coprocessors keep the MCR and MRC hook, and a few templates run on
//! the IR interpreter (the full check against qemu-arm -cpu pxa270 is
//! `tests/qemu/xscale.py`). The `qemu_differs_*` tests pin the rules where a
//! public source fixes the result and QEMU 8.2.10 gives another; each names
//! the source and QEMU's value for the same input.

use relift_cpu_arm32::decode::{Encoding, Profile, decode_a32_for};
use relift_cpu_arm32::lift::{self, COND_FAIL, LiftError};
use relift_cpu_arm32::regs::{self, Mode};
use relift_ir::interp::{self, Error, FlatMemory, Intrinsics, State};
use relift_ir::{Flow, Reg};

const PC: u32 = 0x0200_0100;

#[derive(Default)]
struct Cp {
    calls: Vec<(&'static str, Vec<u128>)>,
}

impl Intrinsics for Cp {
    fn call(&mut self, name: &'static str, args: &[u128]) -> Result<u128, Error> {
        self.calls.push((name, args.to_vec()));
        Ok(0)
    }
}

struct Cpu {
    st: State,
    mem: FlatMemory,
    cp: Cp,
}

impl Cpu {
    fn new() -> Cpu {
        let mut st = State::new(regs::regs_xscale().len());
        st.regs[regs::M.index()] = u128::from(Mode::Usr.bits());
        Cpu {
            st,
            mem: FlatMemory {
                base: 0x0200_0000,
                bytes: vec![0; 0x100],
            },
            cp: Cp::default(),
        }
    }
    fn get(&self, r: Reg) -> u64 {
        self.st.regs[r.index()] as u64
    }
    fn put(&mut self, r: Reg, v: u64) {
        self.st.regs[r.index()] = u128::from(v);
    }
    fn run(&mut self, word: u32) -> u32 {
        let l = lift::lift_for(word, PC, false, Profile::Xscale).expect("lifts");
        let out = interp::run(&l.block, &mut self.st, &mut self.mem, &mut self.cp).expect("runs");
        match out.flow {
            Flow::Trap(COND_FAIL) => PC + 4,
            _ => out.next as u32,
        }
    }
}

#[test]
fn iwmmxt_words_decode_only_on_xscale() {
    for (w, e) in [
        (0xee32_1183u32, Encoding::WADD_A1),
        (0xee20_3012, Encoding::TMIA_A1),
        (0xec43_2000, Encoding::TMCRR_A1),
        (0xed52_11ff, Encoding::WLDRD_A1),
        (0xfd92_9101, Encoding::WLDRWC_A1),
    ] {
        assert_eq!(decode_a32_for(w, Profile::Xscale), Some(e));
        assert_ne!(decode_a32_for(w, Profile::V5te), Some(e));
    }
}

#[test]
fn other_coprocessors_keep_the_mcr_hook() {
    assert_eq!(
        decode_a32_for(0xee09_0f11, Profile::Xscale),
        Some(Encoding::MCR_A1)
    );
    let mut c = Cpu::new();
    c.put(regs::r(0), 7);
    c.run(0xee09_0f11);
    assert_eq!(c.cp.calls[0].0, "arm.cp_write");
}

#[test]
fn waddbss_saturates_and_sets_wcssf() {
    let mut c = Cpu::new();
    c.put(regs::wr(2), 0x7f7f_0000_0000_0080);
    c.put(regs::wr(3), 0x0101_0000_0000_0080);
    c.run(0xee32_1183);
    assert_eq!(c.get(regs::wr(1)), 0x7f7f_0000_0000_0080);
    assert_eq!(c.get(regs::wc(1)), 0xc1);
}

#[test]
fn mia_is_tmia_on_wr0() {
    let mut c = Cpu::new();
    c.put(regs::wr(0), 10);
    c.put(regs::r(2), (-3i32) as u32 as u64);
    c.put(regs::r(3), 4);
    c.run(0xee20_3012);
    assert_eq!(c.get(regs::wr(0)), 10u64.wrapping_sub(12));
    c.put(regs::r(2), 0x1234_5678);
    c.put(regs::r(3), 0x9abc_def0);
    c.run(0xec43_2000);
    assert_eq!(c.get(regs::wr(0)), 0x9abc_def0_1234_5678);
}

#[test]
fn wldrd_pre_indexed_writes_back() {
    let mut c = Cpu::new();
    c.mem.bytes[0x18..0x20].copy_from_slice(&0x1122_3344_5566_7788u64.to_le_bytes());
    c.put(regs::r(2), 0x0200_0010);
    c.run(0xedf2_1102);
    assert_eq!(c.get(regs::wr(1)), 0x1122_3344_5566_7788);
    assert_eq!(c.get(regs::r(2)), 0x0200_0018);
}

#[test]
fn qemu_differs_wandn_is_and_not() {
    let mut c = Cpu::new();
    c.put(regs::wr(1), 0xff);
    c.put(regs::wr(3), 1);
    c.run(0xee31_2003);
    assert_eq!(
        c.get(regs::wr(2)),
        0xfe,
        "DUI0204 table 6-3; QEMU gives 0xff"
    );
}

#[test]
fn qemu_differs_wadd_and_wsub_saturate() {
    let mut c = Cpu::new();
    c.put(regs::wr(1), 0x7fff_ffff);
    c.put(regs::wr(3), 0xffff_ffff);
    c.run(0xeeb1_21a3);
    assert_eq!(
        c.get(regs::wr(2)),
        0x7fff_ffff,
        "WSUBWSS; QEMU gives 0x80000000"
    );
    assert_eq!(c.get(regs::wc(1)), 0x08);
    let mut c = Cpu::new();
    c.put(regs::wr(1), 0xffff_ffff);
    c.put(regs::wr(3), 1);
    c.run(0xee91_2183);
    assert_eq!(c.get(regs::wr(2)), 0xffff_ffff, "WADDWUS; QEMU gives 0");
    assert_eq!(c.get(regs::wc(1)), 0x08);
}

#[test]
fn qemu_differs_wpack_saturates() {
    let mut c = Cpu::new();
    c.put(regs::wr(1), 0x0000_8000_0001_7fff);
    c.put(regs::wr(3), 0xffff_00ff_7fff_0100);
    c.run(0xee51_2083);
    assert_eq!(
        c.get(regs::wr(2)),
        0x00ff_ffff_0000_01ff,
        "WPACKHUS; QEMU truncates to 0xffffff00000001ff"
    );
    assert_eq!(c.get(regs::wc(1)), 0xb5);
}

#[test]
fn qemu_differs_wsad_sums_absolute_differences() {
    let mut c = Cpu::new();
    c.put(regs::wr(1), 0);
    c.put(regs::wr(3), 5);
    c.run(0xee11_2123);
    assert_eq!(c.get(regs::wr(2)), 5, "WSADBZ; QEMU gives -5");
}

#[test]
fn qemu_differs_tmia_multiplies_32_by_32() {
    let mut c = Cpu::new();
    c.put(regs::r(8), 0x1_0000);
    c.put(regs::r(5), 0x1_0000);
    c.run(0xee20_5038);
    assert_eq!(
        c.get(regs::wr(1)),
        0x1_0000_0000,
        "DUI0204 4.5.11; QEMU gives 0"
    );
}

#[test]
fn qemu_differs_wldr_wstr_with_p_u_w_clear_are_undefined() {
    for w in [0xec05_6102u32, 0xec15_6102, 0xfc02_1103] {
        assert!(
            matches!(
                lift::lift_for(w, PC, false, Profile::Xscale),
                Err(LiftError::Undefined(_))
            ),
            "{w:08x}: sail-arm LDC/STC decode; QEMU stores 0 or ignores a load"
        );
    }
}

#[test]
fn oracle_rules_from_qemu() {
    let mut c = Cpu::new();
    c.run(0xee10_5110);
    assert_eq!(c.get(regs::r(5)), 0x6905_1051, "TMRC of wCID");
    let mut c = Cpu::new();
    c.put(regs::wr(1), 0x0706_0504_0302_0100);
    c.put(regs::wr(3), 0x0f0e_0d0c_0b0a_0908);
    c.run(0xee41_2023);
    assert_eq!(
        c.get(regs::wr(2)),
        0x0f0e_0d0c_0b0a_0908,
        "WALIGNI #4 is offset 0, wRn OR wRm"
    );
    let mut c = Cpu::new();
    c.put(regs::wr(1), 0x8000_c000_4000_ffff);
    c.put(regs::wc(3), 17);
    c.run(0xee41_2148);
    assert_eq!(c.get(regs::wr(2)), 0x7fff_7fff_0000_7fff, "WSRAHG by 17");
}

#[test]
fn simd_flag_transfers_read_the_field_of_each_element() {
    for casf in [0x8421_c639u32, 0xffff_ffff, 0, 0x7fff_ffff, 0x0000_0008] {
        for size in 0..3u32 {
            let bytes = 1usize << size;
            let fields: Vec<u32> = (0..8 / bytes)
                .map(|e| casf >> (4 * ((e + 1) * bytes - 1)) & 0xf)
                .collect();
            let and = fields.iter().fold(0xf, |a, f| a & f);
            let or = fields.iter().fold(0, |a, f| a | f);
            let mut cases = vec![(0xee13_f130, and), (0xee13_f150, or)];
            for imm in 0..8usize {
                cases.push((0xee13_f170 | imm as u32, fields[imm % fields.len()]));
            }
            for (word, want) in cases {
                let mut c = Cpu::new();
                c.put(regs::wc(2), u64::from(casf));
                c.run(word | (size << 22));
                let got = [regs::N, regs::Z, regs::C, regs::V]
                    .iter()
                    .fold(0, |a, &r| a << 1 | c.get(r) as u32);
                assert_eq!(got, want, "{word:#x} size {size} wCASF {casf:#x}");
            }
        }
    }
    for word in [0xeed3_f130u32, 0xeed3_f150, 0xeed3_f170] {
        assert!(matches!(
            lift::lift_for(word, PC, false, Profile::Xscale),
            Err(LiftError::Undefined(_))
        ));
    }
    let mut c = Cpu::new();
    c.put(regs::wc(2), 0xffff_ffff);
    c.run(0x0e13_f130);
    assert_eq!(c.get(regs::N), 0, "TANDCEQ with Z clear");
}
