//! CAR cartridge images and raw ROM dumps. A CAR file is a 16-byte header
//! (`CART`, the type as a big-endian 32-bit number, the checksum as a
//! big-endian 32-bit sum of every data byte, four unused bytes) and then
//! the ROM. The type numbers, sizes and machines are those of the public
//! cartridge type list of the Atari800 project (`DOC/cart.txt`), read for
//! facts only. A raw dump has no header; its size narrows the type down.

use crate::error::{Error, Result, be32};

/// The header signature.
pub const MAGIC: &[u8; 4] = b"CART";
/// The header length.
pub const HEADER_LEN: usize = 16;

/// The machines a cartridge type plugs into.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Machine {
    /// The 400/800 and XL/XE computers (left slot).
    Computer,
    /// The 800's right slot only.
    Atari800,
    /// The Atari 5200.
    A5200,
}

impl Machine {
    /// A short name for tool output.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Machine::Computer => "800/XL/XE",
            Machine::Atari800 => "800",
            Machine::A5200 => "5200",
        }
    }
}

/// One numbered cartridge type.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct CartType {
    /// The number stored in a CAR header.
    pub id: u32,
    /// The type's name.
    pub name: &'static str,
    /// The ROM size in KiB.
    pub kib: u32,
    /// The machine.
    pub machine: Machine,
}

impl CartType {
    /// The ROM size in bytes.
    #[must_use]
    pub fn len(&self) -> usize {
        self.kib as usize * 1024
    }

    /// Whether the size is zero; never, for a listed type.
    #[must_use]
    pub fn is_empty(&self) -> bool {
        self.kib == 0
    }
}

const fn t(id: u32, kib: u32, machine: Machine, name: &'static str) -> CartType {
    CartType {
        id,
        name,
        kib,
        machine,
    }
}

/// The numbered types.
pub const TYPES: &[CartType] = &[
    t(1, 8, Machine::Computer, "Standard 8 KB cartridge"),
    t(2, 16, Machine::Computer, "Standard 16 KB cartridge"),
    t(
        3,
        16,
        Machine::Computer,
        "OSS two chip 16 KB cartridge (034M)",
    ),
    t(4, 32, Machine::A5200, "Standard 32 KB 5200 cartridge"),
    t(5, 32, Machine::Computer, "DB 32 KB cartridge"),
    t(6, 16, Machine::A5200, "Two chip 16 KB 5200 cartridge"),
    t(7, 40, Machine::A5200, "Two-bank 40 KB 5200 cartridge"),
    t(8, 64, Machine::Computer, "64 KB Williams cartridge"),
    t(9, 64, Machine::Computer, "Express 64 KB cartridge"),
    t(10, 64, Machine::Computer, "Diamond 64 KB cartridge"),
    t(11, 64, Machine::Computer, "SpartaDOS X 64 KB cartridge"),
    t(12, 32, Machine::Computer, "XEGS 32 KB cartridge"),
    t(
        13,
        64,
        Machine::Computer,
        "XEGS 64 KB cartridge (banks 0-7)",
    ),
    t(14, 128, Machine::Computer, "XEGS 128 KB cartridge"),
    t(15, 16, Machine::Computer, "OSS one chip 16 KB cartridge"),
    t(16, 16, Machine::A5200, "One chip 16 KB 5200 cartridge"),
    t(17, 128, Machine::Computer, "Decoded Atrax 128 KB cartridge"),
    t(18, 40, Machine::Computer, "Two-bank 40 KB cartridge"),
    t(19, 8, Machine::A5200, "Standard 8 KB 5200 cartridge"),
    t(20, 4, Machine::A5200, "Standard 4 KB 5200 cartridge"),
    t(21, 8, Machine::Atari800, "Right slot 8 KB cartridge"),
    t(22, 32, Machine::Computer, "32 KB Williams cartridge"),
    t(23, 256, Machine::Computer, "XEGS 256 KB cartridge"),
    t(24, 512, Machine::Computer, "XEGS 512 KB cartridge"),
    t(25, 1024, Machine::Computer, "XEGS 1 MB cartridge"),
    t(26, 16, Machine::Computer, "MegaCart 16 KB cartridge"),
    t(27, 32, Machine::Computer, "MegaCart 32 KB cartridge"),
    t(28, 64, Machine::Computer, "MegaCart 64 KB cartridge"),
    t(29, 128, Machine::Computer, "MegaCart 128 KB cartridge"),
    t(30, 256, Machine::Computer, "MegaCart 256 KB cartridge"),
    t(31, 512, Machine::Computer, "MegaCart 512 KB cartridge"),
    t(32, 1024, Machine::Computer, "MegaCart 1 MB cartridge"),
    t(33, 32, Machine::Computer, "Switchable XEGS 32 KB cartridge"),
    t(34, 64, Machine::Computer, "Switchable XEGS 64 KB cartridge"),
    t(
        35,
        128,
        Machine::Computer,
        "Switchable XEGS 128 KB cartridge",
    ),
    t(
        36,
        256,
        Machine::Computer,
        "Switchable XEGS 256 KB cartridge",
    ),
    t(
        37,
        512,
        Machine::Computer,
        "Switchable XEGS 512 KB cartridge",
    ),
    t(
        38,
        1024,
        Machine::Computer,
        "Switchable XEGS 1 MB cartridge",
    ),
    t(39, 8, Machine::Computer, "Phoenix 8 KB cartridge"),
    t(40, 16, Machine::Computer, "Blizzard 16 KB cartridge"),
    t(
        41,
        128,
        Machine::Computer,
        "Atarimax 128 KB Flash cartridge",
    ),
    t(
        42,
        1024,
        Machine::Computer,
        "Atarimax 1 MB Flash cartridge (old)",
    ),
    t(43, 128, Machine::Computer, "SpartaDOS X 128 KB cartridge"),
    t(44, 8, Machine::Computer, "OSS 8 KB cartridge"),
    t(
        45,
        16,
        Machine::Computer,
        "OSS two chip 16 KB cartridge (043M)",
    ),
    t(46, 4, Machine::Computer, "Blizzard 4 KB cartridge"),
    t(47, 32, Machine::Computer, "AST 32 KB cartridge"),
    t(48, 64, Machine::Computer, "Atrax SDX 64 KB cartridge"),
    t(49, 128, Machine::Computer, "Atrax SDX 128 KB cartridge"),
    t(50, 64, Machine::Computer, "Turbosoft 64 KB cartridge"),
    t(51, 128, Machine::Computer, "Turbosoft 128 KB cartridge"),
    t(52, 32, Machine::Computer, "Ultracart 32 KB cartridge"),
    t(53, 8, Machine::Computer, "Low bank 8 KB cartridge"),
    t(54, 128, Machine::Computer, "SIC! 128 KB cartridge"),
    t(55, 256, Machine::Computer, "SIC! 256 KB cartridge"),
    t(56, 512, Machine::Computer, "SIC! 512 KB cartridge"),
    t(57, 2, Machine::Computer, "Standard 2 KB cartridge"),
    t(58, 4, Machine::Computer, "Standard 4 KB cartridge"),
    t(59, 4, Machine::Atari800, "Right slot 4 KB cartridge"),
    t(60, 32, Machine::Computer, "Blizzard 32 KB cartridge"),
    t(61, 2048, Machine::Computer, "MegaMax 2 MB cartridge"),
    t(62, 131072, Machine::Computer, "The!Cart 128 MB cartridge"),
    t(63, 4096, Machine::Computer, "Flash MegaCart 4 MB cartridge"),
    t(64, 2048, Machine::Computer, "MegaCart 2 MB cartridge"),
    t(65, 32768, Machine::Computer, "The!Cart 32 MB cartridge"),
    t(66, 65536, Machine::Computer, "The!Cart 64 MB cartridge"),
    t(
        67,
        64,
        Machine::Computer,
        "XEGS 64 KB cartridge (banks 8-15)",
    ),
    t(68, 128, Machine::Computer, "Atrax 128 KB cartridge"),
    t(69, 32, Machine::Computer, "aDawliah 32 KB cartridge"),
    t(70, 64, Machine::Computer, "aDawliah 64 KB cartridge"),
    t(
        71,
        64,
        Machine::A5200,
        "Super Cart 64 KB 5200 cartridge (32K banks)",
    ),
    t(
        72,
        128,
        Machine::A5200,
        "Super Cart 128 KB 5200 cartridge (32K banks)",
    ),
    t(
        73,
        256,
        Machine::A5200,
        "Super Cart 256 KB 5200 cartridge (32K banks)",
    ),
    t(
        74,
        512,
        Machine::A5200,
        "Super Cart 512 KB 5200 cartridge (32K banks)",
    ),
    t(
        75,
        1024,
        Machine::Computer,
        "Atarimax 1 MB Flash cartridge (new)",
    ),
    t(76, 16, Machine::Computer, "16 KB Williams cartridge"),
    t(77, 8, Machine::Computer, "MIO diagnostics 8KB cartridge"),
    t(78, 8, Machine::Computer, "Telelink II cartridge"),
    t(79, 16, Machine::Computer, "Pronto cartridge"),
    t(80, 64, Machine::Computer, "JRC64 cartridge (linear)"),
    t(81, 64, Machine::Computer, "MDDOS cartridge"),
    t(82, 32, Machine::Computer, "COS32 cartridge"),
    t(83, 1024, Machine::Computer, "SIC+ 1024 KB cartridge"),
    t(84, 1032, Machine::Computer, "Corina 1M+8K EEPROM"),
    t(
        85,
        520,
        Machine::Computer,
        "Corina 512K + 512K SRAM + 8K EEPROM",
    ),
    t(86, 8, Machine::Computer, "XE Multicart (8KB)"),
    t(87, 16, Machine::Computer, "XE Multicart (16KB)"),
    t(88, 32, Machine::Computer, "XE Multicart (32KB)"),
    t(89, 64, Machine::Computer, "XE Multicart (64KB)"),
    t(90, 128, Machine::Computer, "XE Multicart (128KB)"),
    t(91, 256, Machine::Computer, "XE Multicart (256KB)"),
    t(92, 512, Machine::Computer, "XE Multicart (512KB)"),
    t(93, 1024, Machine::Computer, "XE Multicart (1024KB)"),
    t(94, 64, Machine::Computer, "Ram-Cart 64 KB cartridge"),
    t(95, 128, Machine::Computer, "Ram-Cart 128 KB cartridge"),
    t(
        96,
        256,
        Machine::Computer,
        "Double Ram-Cart 2x128/256 KB cartridge",
    ),
    t(97, 1024, Machine::Computer, "Ram-Cart 1 MB cartridge"),
    t(98, 2048, Machine::Computer, "Ram-Cart 2 MB cartridge"),
    t(99, 4096, Machine::Computer, "Ram-Cart 4 MB cartridge"),
    t(100, 8192, Machine::Computer, "Ram-Cart 8 MB cartridge"),
    t(101, 16384, Machine::Computer, "Ram-Cart 16 MB cartridge"),
    t(102, 32768, Machine::Computer, "Ram-Cart 32 MB cartridge"),
    t(103, 32, Machine::Computer, "SiDiCar 32 KB cartridge"),
    t(104, 8, Machine::Computer, "J(atari)Cart8(kB)"),
    t(105, 16, Machine::Computer, "J(atari)Cart16(kB)"),
    t(106, 32, Machine::Computer, "J(atari)Cart32(kB)"),
    t(107, 64, Machine::Computer, "J(atari)Cart64(kB)"),
    t(108, 128, Machine::Computer, "J(atari)Cart128(kB)"),
    t(109, 256, Machine::Computer, "J(atari)Cart256(kB)"),
    t(110, 512, Machine::Computer, "J(atari)Cart512(kB)"),
    t(111, 1024, Machine::Computer, "J(atari)Cart1024(kB)"),
    t(112, 512, Machine::Computer, "DCart 512 KB"),
    t(
        159,
        40,
        Machine::A5200,
        "Two-bank 40 KB 5200 cartridge, alternative order",
    ),
    t(160, 64, Machine::Computer, "JRC64 cartridge (interleaved)"),
];

/// The type with number `id`.
#[must_use]
pub fn cart_type(id: u32) -> Option<&'static CartType> {
    TYPES.iter().find(|t| t.id == id)
}

/// The checksum of a CAR header: every data byte summed, wrapping at 32
/// bits.
#[must_use]
pub fn checksum(data: &[u8]) -> u32 {
    data.iter().fold(0u32, |s, b| s.wrapping_add(u32::from(*b)))
}

/// A parsed CAR image.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Car {
    /// The type number.
    pub kind: u32,
    /// The stored checksum.
    pub stored: u32,
    /// The checksum of the data.
    pub computed: u32,
    /// The four unused header bytes.
    pub unused: [u8; 4],
    /// The ROM.
    pub data: Vec<u8>,
}

impl Car {
    /// Read a CAR image without judging it; [`Car::verify`] does that.
    ///
    /// # Errors
    ///
    /// The file is shorter than the header or the signature is wrong.
    pub fn parse(b: &[u8]) -> Result<Car> {
        Error::need("CAR", HEADER_LEN, b.len())?;
        if &b[..4] != MAGIC {
            return Err(Error::Signature("CAR"));
        }
        let data = b[HEADER_LEN..].to_vec();
        let mut unused = [0u8; 4];
        unused.copy_from_slice(&b[12..16]);
        Ok(Car {
            kind: be32(b, 4),
            stored: be32(b, 8),
            computed: checksum(&data),
            unused,
            data,
        })
    }

    /// The listed type, if the number is known.
    #[must_use]
    pub fn cart_type(&self) -> Option<&'static CartType> {
        cart_type(self.kind)
    }

    /// Whether the stored checksum matches the data.
    #[must_use]
    pub fn checksum_ok(&self) -> bool {
        self.stored == self.computed
    }

    /// Whether the data has the size of the listed type.
    #[must_use]
    pub fn size_ok(&self) -> bool {
        self.cart_type().is_some_and(|t| t.len() == self.data.len())
    }

    /// Check the type number, the size and the checksum.
    ///
    /// # Errors
    ///
    /// The type is not listed, the size is not the type's, or the checksum
    /// does not match.
    pub fn verify(&self) -> Result<&'static CartType> {
        let t = self.cart_type().ok_or(Error::UnknownCartType(self.kind))?;
        if t.len() != self.data.len() {
            return Err(Error::malformed(
                "CAR",
                format!(
                    "type {} is {} bytes, the image has {}",
                    t.id,
                    t.len(),
                    self.data.len()
                ),
            ));
        }
        if !self.checksum_ok() {
            return Err(Error::Checksum {
                format: "CAR",
                stored: self.stored,
                computed: self.computed,
            });
        }
        Ok(t)
    }

    /// A CAR image of type `kind` holding `data`, with the right checksum.
    #[must_use]
    pub fn new(kind: u32, data: &[u8]) -> Car {
        Car {
            kind,
            stored: checksum(data),
            computed: checksum(data),
            unused: [0; 4],
            data: data.to_vec(),
        }
    }

    /// The file bytes.
    #[must_use]
    pub fn encode(&self) -> Vec<u8> {
        let mut out = MAGIC.to_vec();
        out.extend_from_slice(&self.kind.to_be_bytes());
        out.extend_from_slice(&self.stored.to_be_bytes());
        out.extend_from_slice(&self.unused);
        out.extend_from_slice(&self.data);
        out
    }
}

/// Where a raw ROM's type came from.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Source {
    /// The image size alone.
    Size,
    /// Chosen by the user.
    Override,
}

impl Source {
    /// A short name for tool output.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Source::Size => "size",
            Source::Override => "override",
        }
    }
}

/// A raw ROM dump and the types its size allows.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Rom {
    /// The image length.
    pub len: usize,
    /// The chosen type.
    pub chosen: Option<&'static CartType>,
    /// Every computer type of this size.
    pub candidates: Vec<&'static CartType>,
    /// Whether another type fits as well.
    pub ambiguous: bool,
    /// Where the choice came from.
    pub source: Source,
    /// Why.
    pub reasons: Vec<String>,
}

impl Rom {
    /// Judge a raw dump from its size: 8 KiB is taken as the standard 8 KiB
    /// cartridge (type 1) and 16 KiB as the standard 16 KiB one (type 2);
    /// other sizes list their candidates. `override_type` is a type number
    /// that replaces the guess.
    ///
    /// # Errors
    ///
    /// The image is empty, or the override is unknown or of another size.
    pub fn guess(b: &[u8], override_type: Option<u32>) -> Result<Rom> {
        if b.is_empty() {
            return Err(Error::Short {
                format: "ROM",
                need: 1,
                have: 0,
            });
        }
        let candidates: Vec<&'static CartType> = TYPES
            .iter()
            .filter(|t| t.len() == b.len() && t.machine != Machine::A5200)
            .collect();
        let mut reasons = vec![format!("{} bytes, no header", b.len())];
        if let Some(id) = override_type {
            let t = cart_type(id).ok_or(Error::UnknownCartType(id))?;
            if t.len() != b.len() {
                return Err(Error::malformed(
                    "ROM",
                    format!("type {id} is {} bytes, the image has {}", t.len(), b.len()),
                ));
            }
            reasons.push(format!("type {id} given explicitly"));
            return Ok(Rom {
                len: b.len(),
                chosen: Some(t),
                candidates,
                ambiguous: false,
                source: Source::Override,
                reasons,
            });
        }
        let chosen = match b.len() {
            8192 => cart_type(1),
            16384 => cart_type(2),
            _ => None,
        };
        if let Some(t) = chosen {
            reasons.push(format!("{} assumed for this size", t.name));
        } else if candidates.is_empty() {
            reasons.push("no listed type has this size".into());
        } else {
            reasons.push("the size alone does not pick a type".into());
        }
        if candidates.len() > 1 {
            reasons.push(format!("{} listed types have this size", candidates.len()));
        }
        Ok(Rom {
            len: b.len(),
            chosen,
            ambiguous: candidates.len() > 1 || chosen.is_none(),
            candidates,
            source: Source::Size,
            reasons,
        })
    }
}
