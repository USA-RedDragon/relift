//! User-supplied ROM roles by size, and the boot sector entry. Nothing here
//! embeds or ships any ROM; the roles only name what a user file is.

use crate::error::{Error, Result};

/// What a user-supplied ROM file is, by its size.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum RomRole {
    /// The IPL ROM, 128 KiB, mapped at 0xFE0000.
    Ipl,
    /// The character generator ROM, 768 KiB, mapped at 0xF00000.
    Cgrom,
    /// The SCSI ROM, 8 KiB, mapped at 0xFC0000.
    Scsi,
}

impl RomRole {
    /// The name used in reports.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            RomRole::Ipl => "ipl",
            RomRole::Cgrom => "cgrom",
            RomRole::Scsi => "scsi",
        }
    }

    /// The exact size of the ROM in bytes.
    #[must_use]
    pub fn size(self) -> usize {
        match self {
            RomRole::Ipl => 128 * 1024,
            RomRole::Cgrom => 768 * 1024,
            RomRole::Scsi => 8 * 1024,
        }
    }

    /// The address the ROM is mapped at.
    #[must_use]
    pub fn address(self) -> u32 {
        match self {
            RomRole::Ipl => 0xFE_0000,
            RomRole::Cgrom => 0xF0_0000,
            RomRole::Scsi => 0xFC_0000,
        }
    }

    /// Identify a ROM by its size.
    ///
    /// # Errors
    ///
    /// No role has this size.
    pub fn identify(len: usize) -> Result<RomRole> {
        [RomRole::Ipl, RomRole::Cgrom, RomRole::Scsi]
            .into_iter()
            .find(|r| r.size() == len)
            .ok_or(Error::UnknownSize(len))
    }
}

/// Where the IPL loads the first record of the boot device.
pub const BOOT_LOAD_ADDRESS: u32 = 0x2000;
/// Bytes of the boot record the IPL reads.
pub const BOOT_LEN: usize = 1024;

/// What discovery needs to know about a boot record.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Boot<'a> {
    /// The first 1024 bytes of the boot device.
    pub bytes: &'a [u8],
    /// Where the IPL loads them and jumps.
    pub load_address: u32,
    /// The target of a leading `bra`, as an absolute address, when there is one.
    pub branch_target: Option<u32>,
}

impl<'a> Boot<'a> {
    /// Describe the boot record at the start of a device.
    ///
    /// # Errors
    ///
    /// The device is shorter than one boot record.
    pub fn parse(bytes: &'a [u8]) -> Result<Boot<'a>> {
        let bytes = bytes
            .get(..BOOT_LEN)
            .ok_or(Error::Truncated("boot record"))?;
        let branch_target = if bytes[0] == 0x60 {
            let disp = match bytes[1] {
                0 => i64::from(i16::from_be_bytes([bytes[2], bytes[3]])),

                d => i64::from(i8::from_be_bytes([d])),
            };
            u32::try_from(i64::from(BOOT_LOAD_ADDRESS) + 2 + disp).ok()
        } else {
            None
        };
        Ok(Boot {
            bytes,
            load_address: BOOT_LOAD_ADDRESS,
            branch_target,
        })
    }
}
