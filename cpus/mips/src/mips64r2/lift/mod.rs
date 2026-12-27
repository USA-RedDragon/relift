mod generated;
mod rt;

use std::fmt;

pub use relift_ir::Endian;
use relift_ir::{Block, Builder, Flow, Width};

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
pub const ADDRESS_ERROR_LOAD: u32 = crate::common::rt::EXC_GUARD + rt::Exc::AdEL.code();
/// Guarded partial loads, indexed by byte width minus one.
pub const LOAD_PART: [&str; 8] = [
    "mips64r2.load_if8",
    "mips64r2.load_if16",
    "mips64r2.load_if24",
    "mips64r2.load_if32",
    "mips64r2.load_if40",
    "mips64r2.load_if48",
    "mips64r2.load_if56",
    "mips64r2.load_if64",
];
/// Guarded partial stores, indexed by byte width minus one.
pub const STORE_PART: [&str; 8] = [
    "mips64r2.store_if8",
    "mips64r2.store_if16",
    "mips64r2.store_if24",
    "mips64r2.store_if32",
    "mips64r2.store_if40",
    "mips64r2.store_if48",
    "mips64r2.store_if56",
    "mips64r2.store_if64",
];

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum LiftError {
    AddressWidth(Width),
    UnalignedPc(u64),
    Truncated,
    Unsupported(u32),
    MissingDelaySlot,
    InDelaySlot(Encoding),
    MissingTemplate(Encoding),
}

impl fmt::Display for LiftError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match *self {
            Self::AddressWidth(width) => {
                write!(f, "unsupported MIPS64r2 address width {}", width.bits())
            }
            Self::UnalignedPc(pc) => write!(f, "unaligned MIPS64r2 PC {pc:#018x}"),
            Self::Truncated => f.write_str("truncated MIPS64r2 instruction"),
            Self::Unsupported(word) => write!(f, "unsupported MIPS64r2 word {word:#010x}"),
            Self::MissingDelaySlot => f.write_str("missing delay slot for MIPS64r2 branch"),
            Self::InDelaySlot(enc) => {
                write!(f, "unsupported MIPS64r2 {} in delay slot", enc.name())
            }
            Self::MissingTemplate(enc) => write!(f, "MIPS64r2 {} has no template", enc.name()),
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
        if enc.has_delay_slot() || enc == Encoding::Syscall {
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

/// Lifts one instruction or a branch and its delay slot using 64-bit GPRs.
/// `address_width` selects 32-bit or 64-bit virtual addresses and PCs.
pub fn lift(
    pc: u64,
    word: &[u8],
    slot: Option<&[u8]>,
    endian: Endian,
    address_width: Width,
) -> Result<Lifted, LiftError> {
    let pc = match address_width {
        Width::W32 => u64::from(pc as u32),
        Width::W64 => pc,
        _ => return Err(LiftError::AddressWidth(address_width)),
    };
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
    let mut st = St {
        core: Core::new(pc, None, endian),
        endian,
        syscall: false,
    };
    let mut b = Builder::new(*regs::file(), address_width, pc);
    let mut body = lift::body(&mut b, &mut st, pc, word, slot)?;
    if st.syscall {
        body.exit.flow = Flow::Trap(SYSCALL);
    } else {
        let ret = pc.wrapping_add(8) & address_width.mask() as u64;
        match enc {
            Encoding::Jal | Encoding::Jalr => body.exit.flow = Flow::Call { ret },
            Encoding::Jr if (word >> 21) & 31 == 31 => body.exit.flow = Flow::Return,
            _ => {}
        }
    }
    Ok(Lifted {
        block: lift::finish(b, &body),
        encs: body.encs,
    })
}
