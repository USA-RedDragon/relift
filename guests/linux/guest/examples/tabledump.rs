//! `tabledump FILE...`: discovers each static ELF executable (aarch64 or
//! x86-64) and prints its function entries and every jump table, one line
//! each, sorted, so two analyzers' outputs can be compared with diff.

use relift_analyze::discover;
use relift_linux::lift;
use relift_linux::program::{self, Input, Role};

fn main() {
    for path in std::env::args().skip(1) {
        let bytes = std::fs::read(&path).expect("read");
        let input = Input {
            name: path.clone(),
            role: Role::Main,
            paths: Vec::new(),
            bytes,
        };
        let Ok(p) = program::place(vec![input], Vec::new()) else {
            println!("{path}: not placed");
            continue;
        };
        let Some(placed) = p.modules.first() else {
            continue;
        };
        let m = program::module(placed);
        let a = match p.arch {
            relift_linux::cpu::Arch::X64 => discover(&lift::frontend_x64(), &m),
            relift_linux::cpu::Arch::Aarch64 => {
                discover(&lift::frontend(relift_linux::cpu::GuestCpu::CortexA57), &m)
            }
            relift_linux::cpu::Arch::I386 => discover(&lift::frontend_i386(), &m),
            relift_linux::cpu::Arch::Ppc => discover(&lift::frontend_ppc(), &m),
            relift_linux::cpu::Arch::Riscv64 => discover(&relift_linux::riscv::RV64, &m),
            relift_linux::cpu::Arch::Riscv32 => discover(&relift_linux::riscv::RV32, &m),
            relift_linux::cpu::Arch::MipsO32
            | relift_linux::cpu::Arch::MipsO32El
            | relift_linux::cpu::Arch::MipsN32
            | relift_linux::cpu::Arch::MipsN32El
            | relift_linux::cpu::Arch::MipsN64
            | relift_linux::cpu::Arch::MipsN64El => {
                discover(&relift_linux::mips::Mips::for_object(&placed.object), &m)
            }
            relift_linux::cpu::Arch::Arm => discover(&relift_linux::arm::ArmLinux::default(), &m),
        };
        let name = path.rsplit('/').next().unwrap_or(&path);
        for (e, f) in &a.functions {
            println!("{name} fn {e:#x}");
            for (j, t) in &f.tables {
                let ts: Vec<String> = t.iter().map(|x| format!("{x:#x}")).collect();
                println!("{name} table {e:#x} {j:#x} [{}]", ts.join(" "));
            }
        }
    }
}
