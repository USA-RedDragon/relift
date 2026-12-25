//! Identifying a user-supplied ROM by size and SHA-256.
//!
//! The table holds hashes and names only, never ROM bytes. Sources, read
//! 2026-12-25:
//!
//! - Spectrum ROMs: the hashes of the files in the Debian non-free package
//!   `spectrum-roms` 20081224 (Fuse's ROM set), computed from its upstream
//!   tarball; the SHA-1 of each file matches the values published by the
//!   Sinclair Wiki page <https://sinclair.wiki.zxnet.co.uk/wiki/ROM_images>
//!   and the RetroBIOS Fuse page <https://abdess.github.io/retrobios/emulators/fuse/>
//!   for `48`, `128-0`, `128-1`, `plus3-0` and `plus3-1`. The SHA-1 of
//!   `plus3-2` and `plus3-3` equals that of the copies in the fbzx project's
//!   ROM folder; the `+2` pair has no second published hash that was found.
//! - CPC ROMs: the ROM set shipped with Caprice32, whose SHA-1 values
//!   (`56d39c46`, `073a7665`, `5977adba`, `39102c8e`) are published on
//!   <https://abdess.github.io/retrobios/emulators/cap32/>; the SHA-256 here
//!   was computed from those files, after the SHA-1 matched.
//!
//! Left out: ROMs of other languages, the Interface 1 and Timex ROMs, the
//! `+2A/+3 v4.1` set and the CPC Plus cartridge ROMs, for which no hash was
//! checked.

use sha2::{Digest, Sha256};

use crate::machine::Machine;

/// What a known ROM is.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Known {
    /// The name.
    pub name: &'static str,
    /// The size in bytes.
    pub len: usize,
    /// The lowercase SHA-256 in hex.
    pub sha256: &'static str,
    /// The machines it belongs to.
    pub machines: &'static [Machine],
}

const SPECTRUM_48: &[Machine] = &[Machine::Zx48];
const SPECTRUM_128: &[Machine] = &[Machine::Zx128];
const SPECTRUM_P2: &[Machine] = &[Machine::ZxPlus2];
const SPECTRUM_P3: &[Machine] = &[Machine::ZxPlus3];
const CPC_464: &[Machine] = &[Machine::Cpc464];
const CPC_664: &[Machine] = &[Machine::Cpc664];
const CPC_6128: &[Machine] = &[Machine::Cpc6128];
const CPC_DOS: &[Machine] = &[Machine::Cpc664, Machine::Cpc6128];

/// Every ROM the table knows.
pub const KNOWN: &[Known] = &[
    Known {
        name: "48K BASIC",
        len: 16384,
        sha256: "d55daa439b673b0e3f5897f99ac37ecb45f974d1862b4dadb85dec34af99cb42",
        machines: SPECTRUM_48,
    },
    Known {
        name: "128K ROM 0",
        len: 16384,
        sha256: "3ba308f23b9471d13d9ba30c23030059a9ce5d4b317b85b86274b132651d1425",
        machines: SPECTRUM_128,
    },
    Known {
        name: "128K ROM 1",
        len: 16384,
        sha256: "8d93c3342321e9d1e51d60afcd7d15f6a7afd978c231b43435a7c0757c60b9a3",
        machines: SPECTRUM_128,
    },
    Known {
        name: "+2 ROM 0",
        len: 16384,
        sha256: "51dc881d1d3e8242972390224e7cfd8650987d9a620e086aca9dfdf6988fcbf1",
        machines: SPECTRUM_P2,
    },
    Known {
        name: "+2 ROM 1",
        len: 16384,
        sha256: "ae6d95f1e6d16c3d1c947b77e6087952f3204b7930c6cadae3769289a1f5a1b9",
        machines: SPECTRUM_P2,
    },
    Known {
        name: "+2A/+3 v4.0 ROM 0",
        len: 16384,
        sha256: "841d54545c743a7202fb9b068534ed906a08cc657a19955ae20a8de5af8ab185",
        machines: SPECTRUM_P3,
    },
    Known {
        name: "+2A/+3 v4.0 ROM 1",
        len: 16384,
        sha256: "6d6ccab28f255b01c8cd89ceab9e7b60247f4610471118092f290f6c7768b7e3",
        machines: SPECTRUM_P3,
    },
    Known {
        name: "+2A/+3 v4.0 ROM 2",
        len: 16384,
        sha256: "c5590212a269117657ce611acbac582e41e9db87dc78db480da2615e413b2da6",
        machines: SPECTRUM_P3,
    },
    Known {
        name: "+2A/+3 v4.0 ROM 3",
        len: 16384,
        sha256: "8ec5cb9fd7ec24a041800314bb5a2c99be02f7e50745194eb649ed6d9085bd1f",
        machines: SPECTRUM_P3,
    },
    Known {
        name: "CPC 464 OS and BASIC 1.0",
        len: 32768,
        sha256: "00960d9bf75b2b90856c970f1aa078e1e2aa028b2c104f1dded0262f5d37b15e",
        machines: CPC_464,
    },
    Known {
        name: "CPC 664 OS and BASIC 1.1",
        len: 32768,
        sha256: "1fcb20cf169f170774bf94954db9372c95edd038a5cb8e5199774552b93f8747",
        machines: CPC_664,
    },
    Known {
        name: "CPC 6128 OS and BASIC 1.1",
        len: 32768,
        sha256: "31c3668c67bea027dab698ece233c9434d9324f9ba7dac84db58f400b6689562",
        machines: CPC_6128,
    },
    Known {
        name: "AMSDOS",
        len: 16384,
        sha256: "ea65e0fb44ee93ede4b6c507509b7e5ddf497fb7155023bea91ef229469fa04d",
        machines: CPC_DOS,
    },
];

/// The lowercase hex SHA-256 of `bytes`.
#[must_use]
pub fn sha256_hex(bytes: &[u8]) -> String {
    let d = Sha256::digest(bytes);
    d.iter().map(|b| format!("{b:02x}")).collect()
}

/// A ROM file looked up in the table.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Identity {
    /// The file size.
    pub len: usize,
    /// Its SHA-256.
    pub sha256: String,
    /// The table entry, when the hash is known.
    pub known: Option<&'static Known>,
}

/// Identify a ROM by its size and hash.
#[must_use]
pub fn identify(bytes: &[u8]) -> Identity {
    let sha256 = sha256_hex(bytes);
    let known = KNOWN
        .iter()
        .find(|k| k.len == bytes.len() && k.sha256 == sha256);
    Identity {
        len: bytes.len(),
        sha256,
        known,
    }
}

/// Whether a file of this size can only be a ROM image of the guest: 16 or
/// 32 KiB, or a whole ROM set of 48 to 64 KiB.
#[must_use]
pub fn plausible_size(len: usize) -> bool {
    matches!(len, 16384 | 32768 | 49152 | 65536)
}
