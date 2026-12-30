//! The initial program loader of an FM Towns boot disc: sector 0 of the
//! first data track.
//!
//! A signature at byte 0 leaves the first instruction at byte 4. With a
//! three-byte jump prefix, execution would instead start at byte 0. The
//! addresses reported here assume a real-mode load segment of B000.
//!
//! Sources: neetan's boot search (`crates/machine_towns/src/bus/bios/
//! bootstrap.rs`, BSD-3-Clause, commit 80bbb99d) and the Tsugaru symbol
//! table of the boot ROM's own IPL (`symtables/2MX_FDBOOT.txt`, entry
//! B000:0004), both read as facts. The disc image is a plain dump: nothing
//! here needs keys.

use crate::disc::{Disc, SectorReader, USER};
use crate::error::{Error, Result};

/// The signature that marks a boot record.
pub const SIGNATURE: &[u8; 4] = b"IPL4";
/// The real-mode segment the boot ROM loads the IPL at.
pub const LOAD_SEGMENT: u16 = 0xB000;
/// The physical address the boot ROM loads the IPL at.
pub const LOAD_ADDRESS: u32 = 0xB_0000;
/// The entry offset when the signature is at offset 0.
pub const ENTRY_AFTER_SIGNATURE: u16 = 4;
/// The entry offset when the signature is at offset 3.
pub const ENTRY_AT_START: u16 = 0;
const JUMP_SIGNATURE_AT: usize = 3;

/// Where the signature sits in the sector.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum SignatureAt {
    /// At offset 0: the code follows the signature.
    Start,
    /// At offset 3: a three-byte jump comes first.
    AfterJump,
}

/// The first sector of a disc.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Ipl {
    /// The 2048 bytes of the sector.
    pub bytes: Vec<u8>,
    /// Where the `IPL4` signature is, or `None` when the sector is not a
    /// boot record.
    pub signature: Option<SignatureAt>,
}

impl Ipl {
    /// Read sector 0 of the first data track.
    ///
    /// # Errors
    ///
    /// The disc has no data track or the sector cannot be read.
    pub fn read(disc: &Disc) -> Result<Ipl> {
        let track = disc
            .data_track()
            .ok_or_else(|| Error::Unsupported("the disc has no data track".to_owned()))?;
        let mut sector = [0u8; USER];
        disc.read_user(track.start_lba, &mut sector)?;
        Ok(Ipl::parse(&sector))
    }

    /// Classify a sector.
    pub fn parse(sector: &[u8]) -> Ipl {
        let at = |o: usize| sector.get(o..o + 4) == Some(&SIGNATURE[..]);
        let signature = if at(0) {
            Some(SignatureAt::Start)
        } else if at(JUMP_SIGNATURE_AT) {
            Some(SignatureAt::AfterJump)
        } else {
            None
        };
        Ipl {
            bytes: sector.to_vec(),
            signature,
        }
    }

    /// Whether the sector is a boot record.
    pub fn is_bootable(&self) -> bool {
        self.signature.is_some()
    }

    /// The entry offset inside the segment, when bootable.
    pub fn entry_offset(&self) -> Option<u16> {
        self.signature.map(|s| match s {
            SignatureAt::Start => ENTRY_AFTER_SIGNATURE,
            SignatureAt::AfterJump => ENTRY_AT_START,
        })
    }

    /// The entry as segment and offset, when bootable.
    pub fn entry(&self) -> Option<(u16, u16)> {
        self.entry_offset().map(|o| (LOAD_SEGMENT, o))
    }

    /// The entry as a physical address, when bootable.
    pub fn entry_address(&self) -> Option<u32> {
        self.entry_offset().map(|o| LOAD_ADDRESS + u32::from(o))
    }

    /// The bytes from the entry on, the code the boot ROM starts.
    pub fn code(&self) -> &[u8] {
        let from = usize::from(self.entry_offset().unwrap_or(0));
        &self.bytes[from.min(self.bytes.len())..]
    }
}
