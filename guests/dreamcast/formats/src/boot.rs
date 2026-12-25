//! The boot program, with the MIL-CD scrambling permutation.
//!
//! The permutation is a fixed shuffle of 32 byte slices, not cryptography.
//! It follows the public description in KallistiOS `scramble.c`
//! (BSD-licensed, Copyright (c) the KallistiOS authors): the file is cut
//! into 2 MiB chunks and then into chunks of halving size down to 32 bytes,
//! a 16-bit linear generator seeded with the file size picks each chunk's
//! slice order, and a trailing partial slice is left in place.

use crate::error::{Error, Result};
use crate::ipbin::IpBin;

/// The address the boot program is loaded at.
pub const LOAD_ADDRESS: u32 = 0x8C01_0000;

const SLICE: usize = 32;
const MAX_CHUNK: usize = 2 << 20;

/// How the boot file is stored.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Scrambling {
    /// The bytes are the program.
    Plain,
    /// The bytes are a MIL-CD scrambled program.
    Scrambled,
}

/// A boot program ready to load.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct BootProgram {
    /// The address of the first byte, and the entry point.
    pub load_address: u32,
    /// The program bytes after any descrambling.
    pub bytes: Vec<u8>,
    /// How the file was stored.
    pub scrambling: Scrambling,
}

struct Generator(u32);

impl Generator {
    fn next(&mut self) -> u32 {
        self.0 = (self.0 * 2109 + 9273) & 0x7FFF;
        (self.0 + 0xC000) & 0xFFFF
    }
}

fn chunk_sizes(len: usize) -> Vec<usize> {
    let mut sizes = Vec::new();
    let mut remaining = len;
    let mut chunk = MAX_CHUNK;
    while chunk >= SLICE {
        while remaining >= chunk {
            sizes.push(chunk);
            remaining -= chunk;
        }
        chunk >>= 1;
    }
    sizes
}

fn slice_order(count: usize, rng: &mut Generator) -> Vec<usize> {
    let mut idx: Vec<usize> = (0..count).collect();
    let mut order = Vec::with_capacity(count);
    for i in (0..count).rev() {
        let x = (rng.next() as usize * i) >> 16;
        idx.swap(i, x);
        order.push(idx[i]);
    }
    order
}

fn permute(input: &[u8], scramble: bool) -> Vec<u8> {
    let mut rng = Generator(u32::try_from(input.len() & 0xFFFF).unwrap_or(0));
    let mut out = input.to_vec();
    let mut base = 0;
    for chunk in chunk_sizes(input.len()) {
        let order = slice_order(chunk / SLICE, &mut rng);
        for (seq, place) in order.into_iter().enumerate() {
            let stream = base + seq * SLICE;
            let spot = base + place * SLICE;
            if scramble {
                out[stream..stream + SLICE].copy_from_slice(&input[spot..spot + SLICE]);
            } else {
                out[spot..spot + SLICE].copy_from_slice(&input[stream..stream + SLICE]);
            }
        }
        base += chunk;
    }
    out
}

/// Reverses the MIL-CD scrambling of a boot file.
pub fn descramble(file: &[u8]) -> Vec<u8> {
    permute(file, false)
}

/// Applies the MIL-CD scrambling to a program.
pub fn scramble(program: &[u8]) -> Vec<u8> {
    permute(program, true)
}

impl Scrambling {
    /// Infers the storage of the boot file from the IP.BIN: a disc whose
    /// device information does not name a GD-ROM is a CD, and the boot ROM
    /// takes the boot file of a CD in scrambled form. This is inferred from
    /// that public behavior; a file the caller knows better about should use
    /// [`BootProgram::from_file`] with an explicit value.
    pub fn infer(ip: &IpBin) -> Scrambling {
        if ip.is_gd_rom() {
            Scrambling::Plain
        } else {
            Scrambling::Scrambled
        }
    }
}

impl BootProgram {
    /// Builds the program from the boot file bytes.
    pub fn from_file(file: &[u8], scrambling: Scrambling) -> Result<BootProgram> {
        if file.is_empty() {
            return Err(Error::EmptyBoot);
        }
        let bytes = match scrambling {
            Scrambling::Plain => file.to_vec(),
            Scrambling::Scrambled => descramble(file),
        };
        Ok(BootProgram {
            load_address: LOAD_ADDRESS,
            bytes,
            scrambling,
        })
    }

    /// The address one past the last byte.
    pub fn end_address(&self) -> u32 {
        self.load_address + u32::try_from(self.bytes.len()).unwrap_or(u32::MAX)
    }
}
