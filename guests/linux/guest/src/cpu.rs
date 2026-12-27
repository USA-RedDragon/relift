//! The CPU a program runs on and the capabilities the kernel reports for
//! it.
//!
//! The CPU is the project's choice ([`GuestCpu`]), a Cortex-A57 (Armv8.0-A
//! with the Cryptographic Extension and CRC32) unless the project names
//! another. Everything a program can learn about the CPU comes from its one
//! feature set: the auxiliary vector's `AT_HWCAP` and `AT_HWCAP2`, since libc
//! start-up code picks its routines from them (atomics, string functions,
//! crypto) and a program that finds a feature there uses it, and the ID
//! registers an `MRS` at EL0 reads, which the kernel answers for user space
//! (`HWCAP_CPUID`). An instruction of a feature the CPU lacks lifts as
//! undefined, as on the hardware.

use relift_cpu_arm64::cpu::{Cpu, Va};
use relift_cpu_arm64::decode::{Feature, Features};

/// A CPU a Linux program can be lifted for.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum GuestCpu {
    /// The Cortex-A57: Armv8.0-A, the default.
    CortexA57,
    /// The Cortex-A78C: Armv8.2-A with LSE, LRCPC2, DotProd and PAuth2
    /// ([`Features::CORTEX_A78C`]).
    CortexA78C,
}

impl GuestCpu {
    /// The CPU the project's `game.cpu` names (`cortex-a57`, `cortex-a78c`).
    pub fn from_name(name: &str) -> Option<GuestCpu> {
        match name {
            "cortex-a57" => Some(GuestCpu::CortexA57),
            "cortex-a78c" => Some(GuestCpu::CortexA78C),
            _ => None,
        }
    }

    /// Its architecture features.
    pub const fn features(self) -> Features {
        match self {
            GuestCpu::CortexA57 => Features::CORTEX_A57,
            GuestCpu::CortexA78C => Features::CORTEX_A78C,
        }
    }

    /// Its `MIDR_EL1`: Arm's implementer code, the variant, part number and
    /// revision of a Cortex-A57 r1p1 and a Cortex-A78C r0p2.
    pub const fn midr(self) -> u64 {
        match self {
            GuestCpu::CortexA57 => 0x411f_d071,
            GuestCpu::CortexA78C => 0x410f_d4b2,
        }
    }

    /// The CPU to lift for: its features, the process's address layout, and
    /// the kernel's answers to `MRS` of the ID registers.
    pub const fn cpu(self) -> Cpu {
        Cpu::new(self.features(), VA).with_user_ids(self.midr())
    }

    /// The `AT_HWCAP` word of its features, the way the kernel's
    /// `arch/arm64/include/uapi/asm/hwcap.h` numbers them.
    pub fn hwcap(self) -> u64 {
        bits(self.features(), HWCAP) | HWCAP_CPUID
    }

    /// The `AT_HWCAP2` word of its features.
    pub fn hwcap2(self) -> u64 {
        bits(self.features(), HWCAP2)
    }
}

/// The address layout of a process as arm64 Linux sets it: `TCR_EL1`'s T0SZ
/// of 25, `TBI0` for data accesses (a load or store ignores the top byte of
/// its address, as HWASan, Scudo's tagged heaps and some JITs need) and
/// `TBID0`, so an instruction fetch keeps it and faults on a tagged address.
pub const VA: Va = Va::BITS39_TBID;

/// `HWCAP_CPUID`: `MRS` of the ID registers at EL0 is emulated by the kernel.
pub const HWCAP_CPUID: u64 = 1 << 11;

/// The instruction set a program is built for: its executable's machine.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Arch {
    /// 64-bit Arm, the kernel's `arm64` ABI.
    Aarch64,
    /// 32-bit x86, the kernel's `i386` ABI (`int 0x80`, `sysenter`).
    I386,
    /// 64-bit x86, the kernel's `x86_64` ABI (`syscall`).
    X64,
    /// 32-bit big-endian PowerPC, the kernel's `ppc` ABI (`sc`), lifted
    /// for the 750 (the CPU `qemu-ppc` models by default).
    Ppc,
    /// 32-bit little-endian Arm, the kernel's EABI (`svc #0`), lifted for
    /// the ARMv6K ARM11 MPCore in ARM state with VFPv2.
    Arm,
    /// 64-bit little-endian RISC-V Linux.
    Riscv64,
    /// 32-bit little-endian RISC-V Linux.
    Riscv32,
    /// MIPS32r2 o32 soft-float, big-endian.
    MipsO32,
    /// MIPS32r2 o32 soft-float, little-endian.
    MipsO32El,
    /// MIPS64r2 n32 soft-float, big-endian.
    MipsN32,
    /// MIPS64r2 n32 soft-float, little-endian.
    MipsN32El,
    /// MIPS64r2 n64 soft-float, big-endian.
    MipsN64,
    /// MIPS64r2 n64 soft-float, little-endian.
    MipsN64El,
}

impl Arch {
    /// The architecture of `machine`, when the Linux guest runs it.
    pub fn of(machine: relift_objfile::Machine) -> Option<Arch> {
        match machine {
            relift_objfile::Machine::Aarch64 => Some(Arch::Aarch64),
            relift_objfile::Machine::X86 => Some(Arch::I386),
            relift_objfile::Machine::X86_64 => Some(Arch::X64),
            relift_objfile::Machine::Ppc => Some(Arch::Ppc),
            relift_objfile::Machine::Arm => Some(Arch::Arm),
            relift_objfile::Machine::Riscv64 => Some(Arch::Riscv64),
            relift_objfile::Machine::Riscv32 => Some(Arch::Riscv32),
            relift_objfile::Machine::Mips32 => Some(Arch::MipsO32),
            relift_objfile::Machine::Mips32El => Some(Arch::MipsO32El),
            relift_objfile::Machine::MipsN32 => Some(Arch::MipsN32),
            relift_objfile::Machine::MipsN32El => Some(Arch::MipsN32El),
            relift_objfile::Machine::Mips64 => Some(Arch::MipsN64),
            relift_objfile::Machine::Mips64El => Some(Arch::MipsN64El),
            _ => None,
        }
    }

    /// The machine of a file of this architecture.
    pub fn machine(self) -> relift_objfile::Machine {
        match self {
            Arch::Aarch64 => relift_objfile::Machine::Aarch64,
            Arch::I386 => relift_objfile::Machine::X86,
            Arch::X64 => relift_objfile::Machine::X86_64,
            Arch::Ppc => relift_objfile::Machine::Ppc,
            Arch::Arm => relift_objfile::Machine::Arm,
            Arch::Riscv64 => relift_objfile::Machine::Riscv64,
            Arch::Riscv32 => relift_objfile::Machine::Riscv32,
            Arch::MipsO32 => relift_objfile::Machine::Mips32,
            Arch::MipsO32El => relift_objfile::Machine::Mips32El,
            Arch::MipsN32 => relift_objfile::Machine::MipsN32,
            Arch::MipsN32El => relift_objfile::Machine::MipsN32El,
            Arch::MipsN64 => relift_objfile::Machine::Mips64,
            Arch::MipsN64El => relift_objfile::Machine::Mips64El,
        }
    }

    /// The name error messages use.
    pub fn name(self) -> &'static str {
        match self {
            Arch::Aarch64 => "aarch64",
            Arch::I386 => "i386",
            Arch::X64 => "x86_64",
            Arch::Ppc => "ppc",
            Arch::Arm => "arm",
            Arch::Riscv64 => "riscv64",
            Arch::Riscv32 => "riscv32",
            Arch::MipsO32 => "mips",
            Arch::MipsO32El => "mipsel",
            Arch::MipsN32 => "mipsn32",
            Arch::MipsN32El => "mipsn32el",
            Arch::MipsN64 => "mips64",
            Arch::MipsN64El => "mips64el",
        }
    }

    /// Where a position-independent executable loads: its lowest address.
    /// The i386 value is the kernel's `ELF_ET_DYN_BASE` for 32-bit tasks;
    /// PowerPC's is `0x400000`.
    pub fn pie_base(self) -> u64 {
        match self {
            Arch::Aarch64 => 0x4000_0000,
            Arch::I386 => 0x5655_5000,
            Arch::X64 => 0x4000_0000,
            Arch::Ppc => 0x0040_0000,
            Arch::Arm => 0x0040_0000,
            Arch::Riscv64
            | Arch::Riscv32
            | Arch::MipsO32
            | Arch::MipsO32El
            | Arch::MipsN32
            | Arch::MipsN32El
            | Arch::MipsN64
            | Arch::MipsN64El => 0x4000_0000,
        }
    }

    /// The highest address a file may load up to: the guest address space
    /// less what the runtime keeps at its top (the stack, the vDSO page).
    pub fn address_limit(self) -> u64 {
        match self {
            Arch::Aarch64 => 1 << 36,
            Arch::I386 => 0xc000_0000,
            Arch::X64 => 1 << 36,
            Arch::Ppc => 0xc000_0000,
            Arch::Arm => 0xbf00_0000,
            Arch::Riscv64 | Arch::MipsN64 | Arch::MipsN64El => 1 << 36,
            Arch::Riscv32 | Arch::MipsO32 | Arch::MipsO32El | Arch::MipsN32 | Arch::MipsN32El => {
                1 << 32
            }
        }
    }

    /// The `AT_HWCAP` word: the CPU `cpu`'s features on aarch64, `CPUID.1:EDX` on
    /// i386, the 750's `PPC_FEATURE_*` bits on PowerPC.
    pub fn hwcap(self, cpu: GuestCpu) -> u64 {
        match self {
            Arch::Aarch64 => cpu.hwcap(),
            Arch::I386 => I386_CPUID_EDX,
            Arch::X64 => X64_CPUID_EDX,
            Arch::Ppc => PPC_HWCAP_750,
            Arch::Arm => ARM_HWCAP_V6K,
            Arch::Riscv64 | Arch::Riscv32 => (1 << (b'I' - b'A')) | (1 << (b'M' - b'A')),
            Arch::MipsO32
            | Arch::MipsO32El
            | Arch::MipsN32
            | Arch::MipsN32El
            | Arch::MipsN64
            | Arch::MipsN64El => 0,
        }
    }
}

/// `CPUID.1:EDX` of the i386 CPU: FPU, VME, DE, PSE, TSC, MSR, PAE, CX8, SEP,
/// PGE, CMOV, PAT, CLFSH, MMX, FXSR, SSE and SSE2, which is what the
/// lifter's CPU implements; a bit it leaves out is an instruction that does
/// not lift.
pub const I386_CPUID_EDX: u64 = (1 << 0)
    | (1 << 1)
    | (1 << 2)
    | (1 << 3)
    | (1 << 4)
    | (1 << 5)
    | (1 << 6)
    | (1 << 8)
    | (1 << 11)
    | (1 << 13)
    | (1 << 15)
    | (1 << 16)
    | (1 << 19)
    | (1 << 23)
    | (1 << 24)
    | (1 << 25)
    | (1 << 26);

/// `AT_HWCAP` of a 750: `PPC_FEATURE_32`, `PPC_FEATURE_HAS_FPU` and
/// `PPC_FEATURE_HAS_MMU` (the kernel's `cputable.c` entry for the 750).
pub const PPC_HWCAP_750: u64 = 0x8C00_0000;

/// `AT_HWCAP` of the ARMv6K MPCore: `HWCAP_SWP`, `HALF`, `THUMB`,
/// `FAST_MULT`, `VFP`, `EDSP` and `TLS` (the TPIDRURO register, which musl
/// and glibc read the thread pointer from).
pub const ARM_HWCAP_V6K: u64 = 0x80d7;

/// `CPUID.1:EDX` of the x86-64 CPU, which is what `AT_HWCAP` carries there:
/// the same feature bits as the i386 CPU (x86-64 requires FPU, TSC, MSR,
/// PAE, CX8, CMOV, FXSR, SSE and SSE2).
pub const X64_CPUID_EDX: u64 = I386_CPUID_EDX;

/// `AT_HWCAP` bits and the features (all of them) each one needs.
const HWCAP: &[(u32, &[&str])] = &[
    (0, &["FP"]),
    (1, &["AdvSIMD"]),
    (3, &["AES"]),
    (4, &["PMULL"]),
    (5, &["SHA1"]),
    (6, &["SHA256"]),
    (7, &["CRC32"]),
    (8, &["LSE"]),
    (9, &["FP16"]),
    (10, &["FP16"]),
    (12, &["RDM"]),
    (13, &["JSCVT"]),
    (14, &["FCMA"]),
    (15, &["LRCPC"]),
    (16, &["DPB"]),
    (17, &["SHA3"]),
    (18, &["SM3"]),
    (19, &["SM4"]),
    (20, &["DotProd"]),
    (21, &["SHA512"]),
    (22, &["SVE"]),
    (23, &["FHM"]),
    (24, &["DIT"]),
    (25, &["LSE2"]),
    (26, &["LRCPC2"]),
    (27, &["FlagM"]),
    (28, &["SSBS"]),
    (29, &["SB"]),
    (30, &["PAuth", "PACQARMA5"]),
    (31, &["PAuth", "PACQARMA5"]),
];

/// `AT_HWCAP2` bits and the features each one needs.
const HWCAP2: &[(u32, &[&str])] = &[
    (0, &["DPB2"]),
    (7, &["FlagM2"]),
    (8, &["FRINTTS"]),
    (13, &["I8MM"]),
    (14, &["BF16"]),
    (15, &["DGH"]),
    (16, &["RNG"]),
    (17, &["BTI"]),
];

/// The word of `table`'s bits whose features `f` all holds.
fn bits(f: Features, table: &[(u32, &[&str])]) -> u64 {
    table
        .iter()
        .filter(|(_, need)| {
            need.iter()
                .all(|n| Feature::from_name(n).is_some_and(|x| f.has(x)))
        })
        .fold(0, |w, (bit, _)| w | 1 << bit)
}

#[cfg(test)]
mod tests {
    use super::*;
    use relift_cpu_arm64::idregs::{ID_AA64ISAR0_EL1, ID_AA64ISAR1_EL1, user_id_reg};

    #[test]
    fn the_a57_reports_armv8_crypto_and_crc32_and_the_id_registers() {
        assert_eq!(GuestCpu::CortexA57.hwcap(), 0b1111_1011 | HWCAP_CPUID);
        assert_eq!(GuestCpu::CortexA57.hwcap2(), 0);
    }

    #[test]
    fn the_a78c_reports_lse_rcpc_and_pauth() {
        let h = GuestCpu::CortexA78C.hwcap();
        for bit in [8, 9, 10, 12, 15, 16, 20, 25, 26, 27, 28, 30, 31] {
            assert_ne!(h & 1 << bit, 0, "bit {bit}");
        }
        for bit in [13, 14, 17, 21, 22, 23, 24, 29] {
            assert_eq!(h & 1 << bit, 0, "bit {bit}");
        }
    }

    #[test]
    fn hwcap_and_the_id_registers_agree() {
        for c in [GuestCpu::CortexA57, GuestCpu::CortexA78C] {
            let f = c.features();
            let h = c.hwcap();
            let isar0 = user_id_reg(&f, c.midr(), ID_AA64ISAR0_EL1).unwrap();
            let isar1 = user_id_reg(&f, c.midr(), ID_AA64ISAR1_EL1).unwrap();
            let on = |bit: u32| h & 1 << bit != 0;
            assert_eq!(on(8), isar0 >> 20 & 0xf >= 2, "{c:?} ATOMICS");
            assert_eq!(on(12), isar0 >> 28 & 0xf >= 1, "{c:?} ASIMDRDM");
            assert_eq!(on(20), isar0 >> 44 & 0xf >= 1, "{c:?} ASIMDDP");
            assert_eq!(on(15), isar1 >> 20 & 0xf >= 1, "{c:?} LRCPC");
            assert_eq!(on(26), isar1 >> 20 & 0xf >= 2, "{c:?} ILRCPC");
            assert_eq!(on(16), isar1 & 0xf >= 1, "{c:?} DCPOP");
            assert_eq!(on(30), isar1 >> 4 & 0xf >= 1, "{c:?} PACA");
            assert_eq!(on(31), isar1 >> 24 & 0xf >= 1, "{c:?} PACG");
        }
    }

    #[test]
    fn the_cpu_names_are_the_project_settings() {
        assert_eq!(
            GuestCpu::from_name("cortex-a78c"),
            Some(GuestCpu::CortexA78C)
        );
        assert_eq!(GuestCpu::from_name("cortex-a57"), Some(GuestCpu::CortexA57));
        assert_eq!(GuestCpu::from_name("m1"), None);
    }

    #[test]
    fn an_architecture_maps_to_its_machine_and_back() {
        use relift_objfile::Machine;
        for a in [Arch::Aarch64, Arch::I386, Arch::X64, Arch::Ppc, Arch::Arm] {
            assert_eq!(Arch::of(a.machine()), Some(a));
        }
        assert_eq!(Arch::of(Machine::Other(8)), None);
        assert_eq!(Arch::I386.hwcap(GuestCpu::CortexA57) & (1 << 26), 1 << 26);
        assert_eq!(
            Arch::Aarch64.hwcap(GuestCpu::CortexA57),
            GuestCpu::CortexA57.hwcap()
        );
    }
}
