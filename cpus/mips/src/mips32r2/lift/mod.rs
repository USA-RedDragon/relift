mod generated;
mod rt;

use std::fmt;

pub use relift_ir::Endian;
use relift_ir::{Block, Builder, Flow, Next, Width};

use super::{
    decode::{self, Encoding},
    regs,
};
use crate::common::{
    lift::{self, Profile, Template},
    rt::Core,
};
use rt::St;

pub use crate::common::rt::IN_DELAY;

pub const SYSCALL: u32 = 0;
/// Full fence guarded by the delay-slot execution predicate.
pub const SYNC_IF: &str = "mips32r2.sync_if";
/// Guarded partial-word load intrinsics, indexed by byte width minus one.
pub const LOAD_PART: [&str; 4] = [
    "mips32r2.load_if8",
    "mips32r2.load_if16",
    "mips32r2.load_if24",
    "mips32r2.load_if32",
];
/// Guarded partial-word store intrinsics, indexed by byte width minus one.
pub const STORE_PART: [&str; 4] = [
    "mips32r2.store_if8",
    "mips32r2.store_if16",
    "mips32r2.store_if24",
    "mips32r2.store_if32",
];
pub const ADDRESS_ERROR_LOAD: u32 = crate::common::rt::EXC_GUARD + rt::Exc::AdEL.code();
pub const ADDRESS_ERROR_STORE: u32 = crate::common::rt::EXC_GUARD + rt::Exc::AdES.code();
pub const DIVISION_BY_ZERO: u32 = 0x2000;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum LiftError {
    UnalignedPc(u32),
    Truncated,
    Unsupported(u32),
    MissingDelaySlot,
    InDelaySlot(Encoding),
    MissingTemplate(Encoding),
}

impl fmt::Display for LiftError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match *self {
            Self::UnalignedPc(pc) => write!(f, "unaligned MIPS32r2 PC {pc:#010x}"),
            Self::Truncated => f.write_str("truncated MIPS32r2 instruction"),
            Self::Unsupported(word) => write!(f, "unsupported MIPS32r2 word {word:#010x}"),
            Self::MissingDelaySlot => f.write_str("missing delay slot for MIPS32r2 branch"),
            Self::InDelaySlot(enc) => {
                write!(f, "unsupported MIPS32r2 {} in delay slot", enc.name())
            }
            Self::MissingTemplate(enc) => write!(f, "MIPS32r2 {} has no template", enc.name()),
        }
    }
}

impl std::error::Error for LiftError {}

type GenFn = Template<St, LiftError>;

pub struct Lifted {
    pub block: Block,
    pub encs: Vec<Encoding>,
}

impl Profile for St {
    const TIMED: bool = false;

    type Enc = Encoding;
    type Err = LiftError;

    fn core(&mut self) -> &mut Core {
        &mut self.core
    }

    fn decode(word: u32) -> Result<Encoding, LiftError> {
        decode::decode(word).ok_or(LiftError::Unsupported(word))
    }

    fn template(enc: Encoding) -> Result<GenFn, LiftError> {
        generated::template(enc).ok_or(LiftError::MissingTemplate(enc))
    }

    fn slot_ok(enc: Encoding) -> Result<(), LiftError> {
        if enc.has_delay_slot() || matches!(enc, Encoding::Syscall | Encoding::Ll | Encoding::Sc) {
            Err(LiftError::InDelaySlot(enc))
        } else {
            Ok(())
        }
    }
}

fn read_word(bytes: &[u8], endian: Endian) -> Result<u32, LiftError> {
    let bytes = bytes.first_chunk().copied().ok_or(LiftError::Truncated)?;
    Ok(match endian {
        Endian::Big => u32::from_be_bytes(bytes),
        Endian::Little => u32::from_le_bytes(bytes),
    })
}

pub fn lift(
    pc: u32,
    word: &[u8],
    slot: Option<&[u8]>,
    endian: Endian,
) -> Result<Lifted, LiftError> {
    if pc & 3 != 0 {
        return Err(LiftError::UnalignedPc(pc));
    }
    let word = read_word(word, endian)?;
    let enc = St::decode(word)?;
    let slot = if enc.has_delay_slot() {
        read_word(slot.ok_or(LiftError::MissingDelaySlot)?, endian)?
    } else {
        0
    };
    let pc = u64::from(pc);
    let mut st = St {
        core: Core::new(pc, None, endian),
        endian,
        syscall: false,
    };
    let mut b = Builder::new(*regs::file(), Width::W32, pc);
    let mut body = lift::body(&mut b, &mut st, pc, word, slot)?;
    if st.syscall {
        body.exit.flow = Flow::Trap(SYSCALL);
    } else {
        let ret = u64::from((pc as u32).wrapping_add(8));
        match enc {
            Encoding::Jal => body.exit.flow = Flow::Call { ret },
            Encoding::Jalr if (word >> 11) & 31 == 31 => body.exit.flow = Flow::Call { ret },
            Encoding::Jr if (word >> 21) & 31 == 31 => body.exit.flow = Flow::Return,
            Encoding::Bgezal if (word >> 21) & 31 == 0 => {
                if let Next::Select { taken, .. } = body.exit.next {
                    body.exit.next = Next::Const(taken);
                }
                body.exit.flow = Flow::Call { ret };
            }
            _ => {}
        }
    }
    Ok(Lifted {
        block: lift::finish(b, &body),
        encs: body.encs,
    })
}
