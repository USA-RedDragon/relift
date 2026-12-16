//! The GameCube's Flipper and the Wii's Hollywood GPU (the same command
//! processor): the command stream the CPU writes through the gather pipe,
//! decoded into register loads and draws.
//!
//! Sources, facts only: YAGCD (the GameCube documentation, sections on the
//! command processor and the vertex formats) and libogc's public headers
//! (`ogc/gx.h`, zlib licence) for register numbers and field layouts.
//! Dolphin (GPL) is used as a behavioural oracle only, never as code.
//!
//! The stream arrives in pieces (32-byte gather pipe bursts), so
//! [`Decoder::decode`] keeps a command that is not complete yet for the next
//! call. A draw's vertex size depends on the CP registers the stream loaded
//! before it (the vertex descriptor and the vertex attribute table), so the
//! decoder keeps those registers.

#![cfg_attr(not(feature = "std"), no_std)]

extern crate alloc;

use alloc::vec::Vec;

pub mod clip;
pub mod config;
pub mod gpu;
pub mod setup;
pub mod shader;
pub mod state;
pub mod texture;
pub mod vertex;
pub mod xf;

pub use config::{Config, Unsupported};
pub use gpu::{Event, Gpu, Stamps};
pub use state::State;

/// A CP register number: the vertex descriptor's low word.
pub const CP_VCD_LO: u8 = 0x50;
/// The vertex descriptor's high word (the texture coordinates).
pub const CP_VCD_HI: u8 = 0x60;
/// The vertex attribute table's first word, for format 0 (formats 0 to 7
/// follow): position, normal, colours, texture coordinate 0.
pub const CP_VAT_A: u8 = 0x70;
/// The second word: texture coordinates 1 to 4.
pub const CP_VAT_B: u8 = 0x80;
/// The third word: texture coordinates 4 to 7.
pub const CP_VAT_C: u8 = 0x90;

/// The primitive of a draw (opcode bits 7 to 3).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Primitive {
    /// 0x80 and 0x88: quads, with a triangle for three trailing vertices.
    Quads,
    /// 0x90: separate triangles.
    Triangles,
    /// 0x98: a triangle strip.
    TriangleStrip,
    /// 0xA0: a triangle fan.
    TriangleFan,
    /// 0xA8: separate lines.
    Lines,
    /// 0xB0: a line strip.
    LineStrip,
    /// 0xB8: points.
    Points,
}

impl Primitive {
    fn of(op: u8) -> Option<Primitive> {
        Some(match op & 0xF8 {
            0x80 | 0x88 => Primitive::Quads,
            0x90 => Primitive::Triangles,
            0x98 => Primitive::TriangleStrip,
            0xA0 => Primitive::TriangleFan,
            0xA8 => Primitive::Lines,
            0xB0 => Primitive::LineStrip,
            0xB8 => Primitive::Points,
            _ => return None,
        })
    }
}

/// One command of the stream.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Command {
    /// 0x00.
    Nop,
    /// 0x08: a CP register (vertex formats, array bases and strides).
    Cp {
        /// The register.
        reg: u8,
        /// Its new value.
        value: u32,
    },
    /// 0x10: consecutive XF (transform unit) registers or memory words from
    /// `addr`.
    Xf {
        /// The first address.
        addr: u16,
        /// The words, in order.
        values: Vec<u32>,
    },
    /// 0x20, 0x28, 0x30, 0x38: XF memory loaded from an indexed array
    /// (position matrices, normal matrices, texture matrices, lights).
    XfIndexed {
        /// Which array: 0 to 3 for opcodes 0x20 to 0x38 (CP arrays 12 to 15).
        array: u8,
        /// The array index.
        index: u16,
        /// The number of words, 1 to 16.
        len: u8,
        /// The first XF address.
        addr: u16,
    },
    /// 0x40: a display list in memory.
    CallList {
        /// Its physical address.
        addr: u32,
        /// Its size in bytes.
        size: u32,
    },
    /// 0x44: a metrics command. No counter reset is implied.
    Metrics,
    /// 0x48: the vertex cache is invalidated.
    InvalidateVertexCache,
    /// 0x61: a BP (blitting processor: rasterizer, texture units, TEV,
    /// pixel engine) register.
    Bp {
        /// The register (bits 31 to 24).
        reg: u8,
        /// Its new 24-bit value.
        value: u32,
    },
    /// 0x80 to 0xBF: a draw.
    Draw {
        /// The primitive.
        prim: Primitive,
        /// The vertex format (opcode bits 2 to 0).
        vat: u8,
        /// The number of vertices.
        count: u16,
        /// The vertices, `count` times the format's size, as sent.
        data: Vec<u8>,
    },
}

/// A stream that cannot be decoded.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Error {
    /// An opcode the command processor does not have, at a stream offset.
    Opcode {
        /// The opcode byte.
        op: u8,
        /// Its offset in the bytes given since the decoder was made (in a
        /// display list: in the list).
        at: u64,
    },
    /// A display list extends beyond physical memory.
    ListRange {
        /// Aligned start address.
        addr: u32,
        /// Aligned length in bytes.
        size: u32,
    },
    /// A list tried to call another list. The nested call was ignored.
    NestedList {
        /// Offset of the ignored call in the list.
        at: u64,
    },
    /// A display list ends inside a command, at the command's offset.
    Truncated {
        /// The command's offset in the list.
        at: u64,
    },
}

impl core::fmt::Display for Error {
    fn fmt(&self, f: &mut core::fmt::Formatter<'_>) -> core::fmt::Result {
        match self {
            Error::Opcode { op, at } => write!(f, "opcode {op:#04x} at stream offset {at:#x}"),
            Error::ListRange { addr, size } => {
                write!(
                    f,
                    "display list at {addr:#x} of size {size:#x} outside memory"
                )
            }
            Error::NestedList { at } => write!(f, "nested display list ignored at {at:#x}"),
            Error::Truncated { at } => {
                write!(f, "a display list ends inside the command at {at:#x}")
            }
        }
    }
}

impl core::error::Error for Error {}

/// List decoding reads only the vertex descriptor and VATs. Array reads,
/// BP masks, XF loads and all draw side effects still run at replay time.
#[derive(Clone, Debug)]
struct DecodedList {
    layout: [u32; 26],
    bytes: Vec<u8>,
    commands: Vec<Command>,
}

/// The decoder: the CP registers it has seen, and the bytes of a command
/// not complete yet.
#[derive(Clone, Debug)]
pub struct Decoder {
    cp: [u32; 256],
    pending: Vec<u8>,
    offset: u64,
    lists: Vec<Option<DecodedList>>,
    #[cfg(test)]
    list_hits: usize,
}

impl Default for Decoder {
    fn default() -> Self {
        Decoder {
            cp: [0; 256],
            pending: Vec::new(),
            offset: 0,
            lists: Vec::new(),
            #[cfg(test)]
            list_hits: 0,
        }
    }
}

fn be32(b: &[u8]) -> u32 {
    u32::from_be_bytes([b[0], b[1], b[2], b[3]])
}

impl Decoder {
    /// A CP register's value as the stream last loaded it.
    pub fn cp(&self, reg: u8) -> u32 {
        self.cp[reg as usize]
    }

    /// The size of one vertex of format `vat` (0 to 7), from the vertex
    /// descriptor and the attribute table.
    pub fn vertex_size(&self, vat: u8) -> usize {
        vertex::Format::of(&self.cp, vat).size()
    }

    /// Decodes what `bytes` completes, with the bytes of an incomplete
    /// command kept from earlier calls; keeps any incomplete tail for the
    /// next call.
    pub fn decode(&mut self, bytes: &[u8]) -> Result<Vec<Command>, Error> {
        match self.decode_lossy(bytes) {
            (out, None) => Ok(out),
            (_, Some(e)) => Err(e),
        }
    }

    /// As [`Decoder::decode`], but keeps the commands before an error: on
    /// an opcode the processor lacks, the commands before it and the
    /// error; the bytes from it on are dropped, so the next call starts
    /// afresh.
    pub fn decode_lossy(&mut self, bytes: &[u8]) -> (Vec<Command>, Option<Error>) {
        let mut out = Vec::new();
        let err = self.walk(bytes, |_, cmd| out.push(cmd));
        (out, err)
    }

    /// Dispatch before sizing the next command: a list can change VCD/VAT.
    fn walk(&mut self, bytes: &[u8], mut emit: impl FnMut(&mut Self, Command)) -> Option<Error> {
        self.pending.extend_from_slice(bytes);
        let buf = core::mem::take(&mut self.pending);
        let mut i = 0;
        let err = loop {
            match self.one(&buf[i..]) {
                Ok(Some((cmd, n))) => {
                    if let Command::Cp { reg, value } = cmd {
                        self.cp[reg as usize] = value;
                    }
                    emit(self, cmd);
                    i += n;
                    self.offset += n as u64;
                }
                Ok(None) => break None,
                Err(op) => {
                    let e = Error::Opcode {
                        op,
                        at: self.offset,
                    };
                    self.offset += (buf.len() - i) as u64;
                    i = buf.len();
                    break Some(e);
                }
            }
        };
        self.pending = buf;
        self.pending.drain(..i);
        err
    }

    /// Decodes a whole display list: its commands, with the CP loads in
    /// it applied as they come; a command cut off at its end is an error
    /// (the stream's pending bytes are not touched).
    pub fn decode_list(&mut self, bytes: &[u8]) -> Result<Vec<Command>, Error> {
        let mut out = Vec::new();
        self.walk_list(bytes, |_, cmd| {
            out.push(cmd);
            Ok(())
        })?;
        Ok(out)
    }

    fn replay_list(
        &mut self,
        addr: u32,
        bytes: Vec<u8>,
        mut emit: impl FnMut(&mut Self, &Command) -> Result<(), Error>,
    ) -> Result<(), Error> {
        // Bound retention independently of the guest's list length and number
        // of tiny commands. Decode malformed lists in order, never cache them.
        const SLOTS: usize = 256;
        const MAX_COMMANDS: usize = 512;
        if bytes.is_empty() || bytes.len() > 16384 {
            return self.walk_list(&bytes, |dec, cmd| emit(dec, &cmd));
        }
        let mut layout = [0; 26];
        layout[0] = self.cp(CP_VCD_LO);
        layout[1] = self.cp(CP_VCD_HI);
        for (group, base) in [CP_VAT_A, CP_VAT_B, CP_VAT_C].into_iter().enumerate() {
            let start = usize::from(base);
            let dst = 2 + group * 8;
            layout[dst..dst + 8].copy_from_slice(&self.cp[start..start + 8]);
        }
        if self.lists.is_empty() {
            self.lists.resize_with(SLOTS, || None);
        }
        let slot = ((addr >> 5).wrapping_mul(0x9e37_79b1) >> 24) as usize;
        if let Some(list) = self.lists[slot].take()
            && list.layout == layout
            && list.bytes == bytes
        {
            #[cfg(test)]
            {
                self.list_hits += 1;
            }
            for cmd in &list.commands {
                if let Command::Cp { reg, value } = cmd {
                    self.cp[*reg as usize] = *value;
                }
                emit(self, cmd)?;
            }
            self.lists[slot] = Some(list);
            return Ok(());
        }
        let mut commands = Vec::new();
        let mut retain = true;
        self.walk_list(&bytes, |dec, cmd| {
            emit(dec, &cmd)?;
            if !matches!(cmd, Command::Nop) {
                if commands.len() == MAX_COMMANDS {
                    retain = false;
                } else {
                    commands.push(cmd);
                }
            }
            Ok(())
        })?;
        if retain {
            self.lists[slot] = Some(DecodedList {
                layout,
                bytes,
                commands,
            });
        }
        Ok(())
    }

    fn walk_list(
        &mut self,
        bytes: &[u8],
        mut emit: impl FnMut(&mut Self, Command) -> Result<(), Error>,
    ) -> Result<(), Error> {
        let mut i = 0;
        let mut nested = None;
        while i < bytes.len() {
            match self.one(&bytes[i..]) {
                Ok(Some((cmd, n))) => {
                    if let Command::Cp { reg, value } = cmd {
                        self.cp[reg as usize] = value;
                    }
                    if matches!(cmd, Command::CallList { .. }) {
                        nested.get_or_insert(Error::NestedList { at: i as u64 });
                    } else {
                        emit(self, cmd)?;
                    }
                    i += n;
                }
                Ok(None) => {
                    return Err(Error::Truncated { at: i as u64 });
                }
                Err(op) => return Err(Error::Opcode { op, at: i as u64 }),
            }
        }
        nested.map_or(Ok(()), Err)
    }

    /// The command at the start of `b` and its length, None when `b` holds
    /// only part of it, or the opcode when it has none.
    fn one(&self, b: &[u8]) -> Result<Option<(Command, usize)>, u8> {
        let Some(&op) = b.first() else {
            return Ok(None);
        };
        let need = |n: usize| b.len() >= n;
        Ok(match op {
            0x00 => Some((Command::Nop, 1)),
            0x08 if need(6) => Some((
                Command::Cp {
                    reg: b[1],
                    value: be32(&b[2..]),
                },
                6,
            )),
            0x10 if need(5) => {
                let h = be32(&b[1..]);
                let n = (h >> 16 & 0xF) as usize + 1;
                if !need(5 + 4 * n) {
                    return Ok(None);
                }
                let values = (0..n).map(|k| be32(&b[5 + 4 * k..])).collect();
                Some((
                    Command::Xf {
                        addr: h as u16,
                        values,
                    },
                    5 + 4 * n,
                ))
            }
            0x20 | 0x28 | 0x30 | 0x38 if need(5) => {
                let v = be32(&b[1..]);
                Some((
                    Command::XfIndexed {
                        array: (op - 0x20) >> 3,
                        index: (v >> 16) as u16,
                        len: (v >> 12 & 0xF) as u8 + 1,
                        addr: (v & 0xFFF) as u16,
                    },
                    5,
                ))
            }
            0x40 if need(9) => Some((
                Command::CallList {
                    addr: be32(&b[1..]) & !31,
                    size: be32(&b[5..]) & !31,
                },
                9,
            )),
            0x44 => Some((Command::Metrics, 1)),
            0x48 => Some((Command::InvalidateVertexCache, 1)),
            0x61 if need(5) => {
                let v = be32(&b[1..]);
                Some((
                    Command::Bp {
                        reg: (v >> 24) as u8,
                        value: v & 0xFF_FFFF,
                    },
                    5,
                ))
            }
            0x08 | 0x10 | 0x20 | 0x28 | 0x30 | 0x38 | 0x40 | 0x61 => None,
            _ => {
                let Some(prim) = Primitive::of(op) else {
                    return Err(op);
                };
                if !need(3) {
                    return Ok(None);
                }
                let count = u16::from_be_bytes([b[1], b[2]]);
                let len = 3 + count as usize * self.vertex_size(op & 7);
                if !need(len) {
                    return Ok(None);
                }
                Some((
                    Command::Draw {
                        prim,
                        vat: op & 7,
                        count,
                        data: b[3..len].to_vec(),
                    },
                    len,
                ))
            }
        })
    }
}

#[cfg(test)]
mod tests;
