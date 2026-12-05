//! The end-to-end check: `tests/prog/kat.c`, compiled for the SPU by
//! `tests/prog/build.sh` with the PS3 toolchain's spu-gcc (GCC 16.1.0)
//! into `tests/prog/kat.elf`, lifted one instruction at a time and run on
//! the IR interpreter from `_start` to its `stop 0x2000`. Its results at
//! local store 0x30000 must equal `tests/prog/expected.txt`, the same C
//! compiled for the host.

use std::collections::HashMap;

use relift_cpu_spu::lift::{HALT, STOP};
use relift_cpu_spu::{LS_SIZE, lift_word, regs};
use relift_ir::interp::{self, Error, FlatMemory, Intrinsics, State};
use relift_ir::{Block, Flow};

struct NoIntrinsics;

impl Intrinsics for NoIntrinsics {
    fn call(&mut self, name: &'static str, _a: &[u128]) -> Result<u128, Error> {
        Err(Error::UnknownIntrinsic(name))
    }
}

fn be16(b: &[u8], at: usize) -> usize {
    usize::from(u16::from_be_bytes([b[at], b[at + 1]]))
}

fn be32(b: &[u8], at: usize) -> usize {
    u32::from_be_bytes(b[at..at + 4].try_into().unwrap()) as usize
}

/// The local store image of an SPU ELF (ELF32, big-endian, machine 23) and
/// its entry.
fn load(elf: &[u8]) -> (Vec<u8>, u32) {
    assert_eq!(&elf[..4], b"\x7fELF");
    assert_eq!((elf[4], elf[5]), (1, 2), "ELF32 big-endian");
    assert_eq!(be16(elf, 18), 23, "an SPU ELF");
    let entry = be32(elf, 24) as u32;
    let (phoff, phentsize, phnum) = (be32(elf, 28), be16(elf, 42), be16(elf, 44));
    let mut ls = vec![0u8; LS_SIZE as usize];
    for i in 0..phnum {
        let p = phoff + i * phentsize;
        if be32(elf, p) != 1 {
            continue;
        }
        let (off, vaddr, filesz) = (be32(elf, p + 4), be32(elf, p + 8), be32(elf, p + 16));
        ls[vaddr..vaddr + filesz].copy_from_slice(&elf[off..off + filesz]);
    }
    (ls, entry)
}

#[test]
fn compiled_program_matches_its_host_build() {
    let dir = concat!(env!("CARGO_MANIFEST_DIR"), "/tests/prog");
    let elf = std::fs::read(format!("{dir}/kat.elf")).expect("kat.elf: run build.sh");
    let expected: Vec<u32> = std::fs::read_to_string(format!("{dir}/expected.txt"))
        .expect("expected.txt")
        .lines()
        .map(|l| u32::from_str_radix(l.trim(), 16).expect("a hex word"))
        .collect();
    let (ls, entry) = load(&elf);
    let mut mem = FlatMemory { base: 0, bytes: ls };
    let mut st = State::new(regs::regs().len());
    let mut blocks: HashMap<u32, Block> = HashMap::new();
    let mut pc = entry;
    let mut steps = 0u64;
    let signal = loop {
        steps += 1;
        assert!(steps < 50_000_000, "no stop after {steps} instructions");
        let block = blocks.entry(pc).or_insert_with(|| {
            let at = pc as usize;
            let w = u32::from_be_bytes(mem.bytes[at..at + 4].try_into().unwrap());
            let l = lift_word(w, pc).unwrap_or_else(|e| panic!("{pc:#07x}: {w:#010x}: {e}"));
            l.block.verify().expect("verifies");
            l.block
        });
        let out = interp::run(block, &mut st, &mut mem, &mut NoIntrinsics).expect("runs");
        match out.flow {
            Flow::Trap(HALT) => panic!("halted at {pc:#07x}"),
            Flow::Trap(code) if code & STOP != 0 => break code & !STOP,
            Flow::Trap(code) => panic!("trap {code:#x} at {pc:#07x}"),
            _ => pc = out.next as u32,
        }
    };
    assert_eq!(signal, 0x2000, "stopped with the program's signal");
    let got: Vec<u32> = (0..expected.len())
        .map(|i| {
            let at = 0x30000 + 4 * i;
            u32::from_be_bytes(mem.bytes[at..at + 4].try_into().unwrap())
        })
        .collect();
    assert_eq!(got, expected, "after {steps} instructions");
}
