//! PowerPC decoder and lifter to `relift-ir`, generated from the Sail POWER
//! model and relift's own Sail (`cpus/ppc/sail`), for the profile a guest
//! names: Xenon (Xbox 360, 64-bit), the Cell PPE (PlayStation 3, 64-bit),
//! Gekko and Broadway (GameCube and Wii, 32-bit), or the Power Mac's G3
//! (750) and G4 (7400, 7410), 32-bit: integer, branch, condition
//! register, load and store, floating point, paired singles, VMX and
//! VMX128. [`Ppc`] is the
//! [`relift_guest::Frontend`] the emitter lifts through.

pub mod decode;
pub mod fpcore;
pub mod frontend;
pub mod lift;
pub mod regs;

pub use decode::{DecodeError, Encoding, decode};
pub use frontend::Ppc;
pub use lift::{LiftError, Lifted, Options, lift, lift_word};

/// A PowerPC CPU: what decides decoding and the mode.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Profile {
    /// The Xbox 360's Xenon: 64-bit registers, run in 64-bit mode.
    Xenon,
    /// The PlayStation 3's Cell PPE: Xenon's core design with 32 vector
    /// registers (no VMX128), a 128-byte data cache line (`dcbz` zeroes
    /// it), and user code run in 64-bit mode (MSR[SF] = 1) with 32-bit
    /// pointers.
    CellPpe,
    /// The GameCube's Gekko: a 32-bit 750CXe derivative.
    Gekko,
    /// The Wii's Broadway: a 32-bit 750CL.
    Broadway,
    /// The Power Mac G3's PowerPC 750: 32-bit, with neither paired singles
    /// nor VMX (IBM PowerPC 740/750 RISC Microprocessor User's Manual).
    G3,
    /// The Power Mac G4's MPC7400 and MPC7410: 32-bit, the 750's
    /// instructions plus VMX (AltiVec) on 32 vector registers and VRSAVE
    /// (MPC7410/MPC7400 RISC Microprocessor User's Manual, Rev. 1, 2002).
    G4,
}

impl Profile {
    /// Whether the CPU is a 64-bit implementation: 64-bit general
    /// registers and the 64-bit-only instructions.
    pub fn is_64(self) -> bool {
        matches!(self, Profile::Xenon | Profile::CellPpe)
    }

    /// Whether the profile's games run in 64-bit mode (MSR[SF] = 1): none
    /// do. Xbox 360 titles run with SF = 0, so carries, overflows, CR0,
    /// branch counts and effective addresses use the low word while the
    /// registers keep all 64 bits (Xenia's PowerPC test corpus shows it).
    /// [`lift::Options::mode64`] overrides it for other code on Xenon.
    pub fn mode64(self) -> bool {
        matches!(self, Profile::CellPpe)
    }

    /// Whether the CPU has VMX (AltiVec) and with it VRSAVE, SPR 256: Xenon
    /// and the Cell PPE. Without it `mfspr` and `mtspr` of SPR 256 are
    /// undefined.
    pub fn has_vmx(self) -> bool {
        matches!(self, Profile::Xenon | Profile::CellPpe | Profile::G4)
    }

    /// Whether the CPU has the Cell PPE's VMX loads and stores of the part
    /// of a quadword on one side of an unaligned address (`lvlx`, `lvrx`,
    /// `stvlx`, `stvrx` and their `l` forms): Xenon and the Cell PPE. The
    /// AltiVec Technology Programming Environments Manual does not define
    /// them, so the 7400 does not have them.
    pub fn has_vmx_left_right(self) -> bool {
        matches!(self, Profile::Xenon | Profile::CellPpe)
    }

    /// Whether the data stream touch instructions (`dst`, `dstt`, `dstst`,
    /// `dststt`, `dss`, `dssall`) decode: the 7400's (MPC7410/MPC7400
    /// User's Manual, 5.3.2.2), lifted as no-ops since relift models no
    /// cache. On Xenon and the Cell PPE they stay undecoded until those
    /// profiles take them.
    pub fn has_data_streams(self) -> bool {
        matches!(self, Profile::G4)
    }

    /// Whether the CPU has the 750CL-family extensions Gekko and Broadway
    /// add to the 750: the paired singles and their quantized loads and
    /// stores, GQR0 to GQR7, HID2, `dcbz_l` with the locked cache and its
    /// DMA (DMAU, DMAL), the write gather pipe (WPAR), IBAT4 to IBAT7 and
    /// DBAT4 to DBAT7, and HID4. The stock 750 and the 7400 have none of
    /// them: their opcodes and SPR numbers are illegal there (750 User's
    /// Manual, appendix A; the 7400 has four IBAT and four DBAT pairs).
    pub fn has_paired_singles(self) -> bool {
        matches!(self, Profile::Gekko | Profile::Broadway)
    }

    /// Whether privileged code on the CPU runs the 32-bit supervisor model
    /// of `sail/system.sail`, with the floating-point unavailable interrupt
    /// of MSR[FP] = 0 before any FPR is read (the operating environment
    /// architecture of the 32-bit implementations): the 750 family and the
    /// 7400.
    pub fn has_fp_unavailable(self) -> bool {
        matches!(
            self,
            Profile::Gekko | Profile::Broadway | Profile::G3 | Profile::G4
        )
    }

    /// The processor version register a privileged `mfspr` of SPR 287
    /// reads on the 32-bit profiles, or `None` on the 64-bit ones, whose
    /// supervisor state relift does not model. Gekko 0x00083214 and
    /// Broadway 0x00087102 are Dolphin's; G3 is a 750 at revision 2.2,
    /// 0x00080202, and G4 a 7400 at revision 2.9, 0x000C0209 (Motorola, PVR
    /// Register Settings, PowerPC Microprocessors, revised 2005; the 7410
    /// reads 0x800C_1nnn).
    pub fn pvr(self) -> Option<u32> {
        match self {
            Profile::Gekko => Some(0x0008_3214),
            Profile::Broadway => Some(0x0008_7102),
            Profile::G3 => Some(0x0008_0202),
            Profile::G4 => Some(0x000C_0209),
            Profile::Xenon | Profile::CellPpe => None,
        }
    }

    /// Whether the CPU has Xenon's VMX128 (the 128-register vector file):
    /// the Cell PPE has VMX's 32 registers only.
    pub fn has_vmx128(self) -> bool {
        matches!(self, Profile::Xenon)
    }

    /// The data cache line `dcbz` zeroes, in bytes: 32 on the 750 family and
    /// Xenon (whose `dcbz128` zeroes 128), 128 on the Cell PPE (Cell
    /// Broadband Engine Programming Handbook 1.1, "the DCache line size for
    /// the dcbz instruction is 128 bytes").
    pub fn dcbz_bytes(self) -> u32 {
        if matches!(self, Profile::CellPpe) {
            128
        } else {
            32
        }
    }
}
