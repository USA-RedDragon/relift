//! What the lifter needs to know about the CPU a guest's code runs on: its
//! architecture features and the virtual address layout its OS gives the
//! process. The guest picks both per program.

use std::fmt;

use crate::decode::Features;

/// The virtual address layout of EL0 code, as `TCR_EL1` sets it: the size
/// of each half of the address space and whether loads, stores and
/// branches ignore the top byte. Pointer authentication codes sit in the
/// bits above the address, so the layout decides where they go.
///
/// Both halves have the same size and the same top-byte setting, and
/// `TBID` is zero.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct Va {
    /// The address bits, `64 - TxSZ`.
    pub bits: u8,
    /// Top-byte ignore (`TBI0` and `TBI1`).
    pub tbi: bool,
    /// Top-byte ignore for data accesses only (`TBID0` and `TBID1`): with
    /// it, instruction addresses and instruction-key authentication codes
    /// keep the top byte.
    pub tbid: bool,
}

impl Va {
    /// A 39-bit address space without top-byte ignore.
    pub const BITS39: Va = Va {
        bits: 39,
        tbi: false,
        tbid: false,
    };

    /// The 47-bit address space with top-byte ignore for data that macOS
    /// gives a process on Apple silicon: on an M2 a data pointer's
    /// authentication code takes bits 54:47, an instruction pointer's bits
    /// 63:47, and a load through a pointer with a tag in the top byte reads
    /// the untagged address (`runtime/tools/macos/pacbits.c`).
    pub const BITS47_TBID: Va = Va {
        bits: 47,
        tbi: true,
        tbid: true,
    };

    /// The 39-bit address space of arm64 Linux as it runs: `TBI0` set and
    /// `TBID0` set, so a load or store ignores the top byte of its address
    /// and an instruction fetch does not (a tagged branch target faults).
    pub const BITS39_TBID: Va = Va {
        bits: 39,
        tbi: true,
        tbid: true,
    };

    /// Every layout a template set is generated for.
    pub const ALL: [Va; 3] = [Va::BITS39, Va::BITS47_TBID, Va::BITS39_TBID];

    /// The `TCR_EL1` fields of the layout: `T0SZ`, `T1SZ`, `TBI0` and
    /// `TBI1`.
    pub const fn tcr_el1(self) -> u64 {
        let sz = 64 - self.bits as u64;
        let tbi = self.tbi as u64;
        let tbid = self.tbid as u64;
        sz | (sz << 16) | (tbi << 37) | (tbi << 38) | (tbid << 51) | (tbid << 52)
    }
}

impl fmt::Display for Va {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        let tbi = match (self.tbi, self.tbid) {
            (false, _) => "without top-byte ignore",
            (true, false) => "with top-byte ignore",
            (true, true) => "with top-byte ignore for data",
        };
        write!(f, "a {}-bit address space {tbi}", self.bits)
    }
}

/// A guest CPU: what the decoder and the lifter take.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct Cpu {
    /// The architecture features: a word of an encoding the CPU lacks is
    /// unallocated, and templates take the CPU's branch of feature tests.
    pub features: Features,
    /// The address layout the OS gives the process.
    pub va: Va,
    /// When the OS answers an `MRS` of the ID registers at EL0 (Linux does),
    /// the `MIDR_EL1` it shows; the other ID registers follow from
    /// `features` ([`crate::idregs::user_id_reg`]). `None`: such an `MRS` is
    /// not lifted.
    pub user_ids: Option<u64>,
}

impl Cpu {
    /// A CPU with `features` running code with the layout `va`.
    pub const fn new(features: Features, va: Va) -> Cpu {
        Cpu {
            features,
            va,
            user_ids: None,
        }
    }

    /// This CPU with the OS answering `MRS` of the ID registers at EL0,
    /// showing `midr` as `MIDR_EL1`.
    pub const fn with_user_ids(self, midr: u64) -> Cpu {
        Cpu {
            user_ids: Some(midr),
            ..self
        }
    }
}
