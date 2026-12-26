//! Whole programs, lifted one instruction at a time and run on the IR
//! interpreter: `tests/prog/kat.c` (compiled C), `tests/prog/gpr.c`
//! (inline assembly for the instructions compilers rarely emit) and
//! `tests/prog/fp.c` (every floating-point instruction over the operands
//! and rounding modes that reach the FPSCR rules), built for
//! 32-bit and 64-bit big-endian PowerPC Linux by `tests/prog/build.sh`,
//! whose output under QEMU (`qemu-ppc`, `qemu-ppc -cpu 750cl`, `-cpu 750`
//! and `-cpu 7400`, and `qemu-ppc64`; `qemu-ppc64 -cpu 970` and the default
//! POWER CPU for the VMX programs, which agree, and `qemu-ppc -cpu 7400` for
//! their 32-bit builds) is in `tests/prog/expected.txt`.

use std::collections::HashMap;

use relift_cpu_ppc::lift::{Options, SC_TRAP, lift_word};
use relift_cpu_ppc::{Profile, regs};
use relift_ir::interp::{self, Error, FlatMemory, GuestMemory, Intrinsics, State};
use relift_ir::{Block, Flow};

const BASE: u64 = 0x1000_0000;

/// The FP core as the runtime gives it.
struct Rt;

impl Intrinsics for Rt {
    fn call(&mut self, name: &'static str, a: &[u128]) -> Result<u128, Error> {
        match name {
            relift_cpu_ppc::fpcore::FCORE => Ok(relift_cpu_ppc::fpcore::eval(
                a[0] as u8,
                a[1] as u64,
                a[2] as u64,
                a[3] as u64,
                a[4] as u8,
            )),
            _ => Err(Error::UnknownIntrinsic(name)),
        }
    }
}
const SIZE: usize = 0x20_0000;

fn be(b: &[u8], off: usize, n: usize) -> u64 {
    b[off..off + n]
        .iter()
        .fold(0, |a, x| (a << 8) | u64::from(*x))
}

/// Loads the PT_LOAD segments of a big-endian ELF32 or ELF64 into memory at
/// `BASE` and gives the entry.
fn load(elf: &[u8], mem: &mut FlatMemory) -> u64 {
    assert_eq!(&elf[..4], b"\x7fELF");
    assert_eq!(elf[5], 2, "big-endian");
    let wide = elf[4] == 2;
    let (entry, phoff, phentsize, phnum) = if wide {
        (
            be(elf, 24, 8),
            be(elf, 32, 8),
            be(elf, 54, 2),
            be(elf, 56, 2),
        )
    } else {
        (
            be(elf, 24, 4),
            be(elf, 28, 4),
            be(elf, 42, 2),
            be(elf, 44, 2),
        )
    };
    for i in 0..phnum as usize {
        let p = phoff as usize + i * phentsize as usize;
        if be(elf, p, 4) != 1 {
            continue;
        }
        let (off, vaddr, filesz) = if wide {
            (be(elf, p + 8, 8), be(elf, p + 16, 8), be(elf, p + 32, 8))
        } else {
            (be(elf, p + 4, 4), be(elf, p + 8, 4), be(elf, p + 16, 4))
        };
        let data = &elf[off as usize..(off + filesz) as usize];
        mem.write(vaddr, data).expect("segment fits");
    }
    entry
}

/// Runs the program until it exits, in the mode Linux runs it (64-bit
/// mode on Xenon); gives its output and exit status.
fn run(elf: &[u8], profile: Profile) -> (String, u64, usize) {
    let mut mem = FlatMemory {
        base: BASE,
        bytes: vec![0; SIZE],
    };
    let mut st = State::new(regs::regs().len());
    let mut pc = load(elf, &mut mem);
    st.regs[regs::gpr(1).index()] = u128::from(BASE + SIZE as u64 - 0x1000);
    let opts = Options {
        profile,
        mode64: profile.is_64(),
        supervisor: false,
    };
    let mut cache: HashMap<u64, Block> = HashMap::new();
    let mut out = Vec::new();
    for steps in 0..200_000_000usize {
        let block = match cache.get(&pc) {
            Some(b) => b,
            None => {
                let mut w = [0u8; 4];
                mem.read(pc, &mut w).expect("code in memory");
                let l = lift_word(u32::from_be_bytes(w), pc, &opts)
                    .unwrap_or_else(|e| panic!("{pc:#x}: {e}"));
                l.block.verify().expect("verifies");
                cache.entry(pc).or_insert(l.block)
            }
        };
        let o = interp::run(block, &mut st, &mut mem, &mut Rt)
            .unwrap_or_else(|e| panic!("{pc:#x}: {e}"));
        if o.flow == Flow::Trap(SC_TRAP) {
            let r = |n: u8| st.regs[regs::gpr(n).index()] as u64;
            match r(0) {
                4 => {
                    let mut buf = vec![0u8; r(5) as usize];
                    mem.read(r(4), &mut buf).expect("write buffer");
                    out.extend_from_slice(&buf);
                    st.regs[regs::gpr(3).index()] = u128::from(r(5));
                }
                1 => return (String::from_utf8(out).expect("text"), r(3), steps),
                n => panic!("system call {n}"),
            }
        }
        pc = o.next;
    }
    panic!("the program did not exit");
}

fn expected(name: &str) -> String {
    let text = include_str!("prog/expected.txt");
    let line = text
        .lines()
        .find_map(|l| l.strip_prefix(&format!("{name}: ")))
        .expect("expected line");
    format!("{line}\n")
}

#[test]
fn the_32_bit_program_matches_qemu_on_gekko() {
    let (out, status, _) = run(include_bytes!("prog/kat-ppc32"), Profile::Gekko);
    assert_eq!(out, expected("kat-ppc32"));
    assert_eq!(status, 117);
}

#[test]
fn the_64_bit_program_matches_qemu_on_xenon() {
    let (out, status, _) = run(include_bytes!("prog/kat-ppc64"), Profile::Xenon);
    assert_eq!(out, expected("kat-ppc64"));
    assert_eq!(status & 0xFF, 117);
}

#[test]
fn the_32_bit_register_program_matches_qemu_on_gekko() {
    let (out, status, _) = run(include_bytes!("prog/gpr-ppc32"), Profile::Gekko);
    assert_eq!(out, expected("gpr-ppc32"));
    assert_eq!(status & 0xFF, 0);
}

#[test]
fn the_64_bit_register_program_matches_qemu_on_xenon() {
    let (out, status, _) = run(include_bytes!("prog/gpr-ppc64"), Profile::Xenon);
    assert_eq!(out, expected("gpr-ppc64"));
    assert_eq!(status & 0xFF, 0);
}

#[test]
fn the_32_bit_floating_point_program_matches_qemu_on_gekko() {
    let (out, _, _) = run(include_bytes!("prog/fp-ppc32"), Profile::Gekko);
    assert_eq!(out, expected("fp-ppc32"));
}

#[test]
fn the_64_bit_floating_point_program_matches_qemu_on_xenon() {
    let (out, _, _) = run(include_bytes!("prog/fp-ppc64"), Profile::Xenon);
    assert_eq!(out, expected("fp-ppc64"));
}

#[test]
fn the_vmx_program_matches_qemu_on_xenon() {
    let (out, _, _) = run(include_bytes!("prog/vmx-ppc64"), Profile::Xenon);
    assert_eq!(out, expected("vmx-ppc64"));
}

#[test]
fn the_vmx_floating_point_program_matches_qemu_on_xenon() {
    let (out, _, _) = run(include_bytes!("prog/vmxfp-ppc64"), Profile::Xenon);
    assert_eq!(out, expected("vmxfp-ppc64"));
}

/// The Cell PPE (the PlayStation 3's PowerPC, MSR[SF] = 1) runs the same
/// 64-bit programs as Xenon: the instruction set and the FP and VMX
/// answers are the core's, and only VMX128 and the cache line differ
/// (`tests/cell.rs`).
#[test]
fn the_64_bit_programs_match_qemu_on_the_cell_ppe() {
    for (name, elf) in [
        ("kat-ppc64", &include_bytes!("prog/kat-ppc64")[..]),
        ("gpr-ppc64", &include_bytes!("prog/gpr-ppc64")[..]),
        ("fp-ppc64", &include_bytes!("prog/fp-ppc64")[..]),
        ("vmx-ppc64", &include_bytes!("prog/vmx-ppc64")[..]),
        ("vmxfp-ppc64", &include_bytes!("prog/vmxfp-ppc64")[..]),
    ] {
        let (out, _, _) = run(elf, Profile::CellPpe);
        assert_eq!(out, expected(name), "{name}");
    }
}

/// The Power Mac's G3 (750) and G4 (7400) run the 32-bit programs as
/// `qemu-ppc -cpu 750` and `-cpu 7400` do, and the G4 the VMX programs
/// built for it; the G3 has no VMX, so their first vector instruction does
/// not decode there (`qemu-ppc -cpu 750` raises SIGILL on it).
#[test]
fn the_32_bit_programs_match_qemu_on_the_g3_and_g4() {
    for p in [Profile::G3, Profile::G4] {
        for (name, elf) in [
            ("kat-ppc32", &include_bytes!("prog/kat-ppc32")[..]),
            ("gpr-ppc32", &include_bytes!("prog/gpr-ppc32")[..]),
            ("fp-ppc32", &include_bytes!("prog/fp-ppc32")[..]),
        ] {
            let (out, _, _) = run(elf, p);
            assert_eq!(out, expected(name), "{name} on {p:?}");
        }
    }
    for (name, elf) in [
        ("vmx-ppc32", &include_bytes!("prog/vmx-ppc32")[..]),
        ("vmxfp-ppc32", &include_bytes!("prog/vmxfp-ppc32")[..]),
    ] {
        let (out, _, _) = run(elf, Profile::G4);
        assert_eq!(out, expected(name), "{name} on G4");
        let r = std::panic::catch_unwind(|| run(elf, Profile::G3));
        let msg = r.expect_err("no VMX on the G3");
        let msg = msg.downcast_ref::<String>().cloned().unwrap_or_default();
        assert!(
            msg.contains("is not on this profile's CPU"),
            "{name}: {msg}"
        );
    }
}
