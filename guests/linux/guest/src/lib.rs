//! The Linux guest: a statically linked aarch64 ELF program over
//! `relift-objfile` and the ARM64 frontend, for the runtime's Linux layer
//! (`runtime/guests/linux`).
//!
//! The program's code is lifted into one unit; its image and the facts the
//! process start needs (segments, entry, program headers, the stack the
//! file asks for) go to `program.c`, which the runtime loads.

pub mod arm;
pub mod cpu;
pub mod library;
pub mod lift;
pub mod mips;
pub mod program;
pub mod riscv;
pub mod sysroot;
pub mod thunks;

/// The guest address space a Linux program for `machine` reserves at start,
/// at the least: for A64, 36 bits when the host refuses 39
/// (`runtime/guests/linux/start.c`). An i386 guest's is its 4 GiB and an
/// x86-64 guest's the same 36-bit fallback; a 32-bit PowerPC guest's its
/// 4 GiB and a 64-bit one's the 36-bit fallback.
#[must_use]
pub fn reservation(machine: relift_objfile::Machine) -> u64 {
    use relift_objfile::Machine;
    match machine {
        Machine::X86
        | Machine::Ppc
        | Machine::Arm
        | Machine::Riscv32
        | Machine::Mips32
        | Machine::Mips32El
        | Machine::MipsN32
        | Machine::MipsN32El => 1 << 32,
        Machine::Aarch64
        | Machine::X86_64
        | Machine::Ppc64
        | Machine::Riscv64
        | Machine::Mips64
        | Machine::Mips64El
        | Machine::Other(_) => 1 << 36,
    }
}
