//! The cartridge header at `$2100`.

use crate::error::{Error, Result};
use crate::map::Layout;

/// The first header byte.
pub const START: u32 = 0x2100;
/// One past the last header byte; code usually starts here.
pub const END: u32 = 0x21D0;
/// Bytes per vector slot: room for a bank load and a long jump.
pub const SLOT: u32 = 6;
/// The maker string every image carries at `$21A4`.
pub const MAKER: [u8; 8] = *b"NINTENDO";

/// The 27 vector slots from `$2102`, in order, with their causes.
pub const VECTORS: [(&str, &str); 27] = [
    ("reset", "Reset"),
    ("prc.copy", "PRC frame copy"),
    ("prc.render", "PRC render"),
    ("timer2.hi", "Timer 2 underflow (upper)"),
    ("timer2.lo", "Timer 2 underflow (lower)"),
    ("timer1.hi", "Timer 1 underflow (upper)"),
    ("timer1.lo", "Timer 1 underflow (lower)"),
    ("timer3.hi", "Timer 3 underflow (upper)"),
    ("timer3.cmp", "Timer 3 comparator"),
    ("clock.32hz", "32 Hz timer"),
    ("clock.8hz", "8 Hz timer"),
    ("clock.2hz", "2 Hz timer"),
    ("clock.1hz", "1 Hz timer"),
    ("ir", "IR receiver"),
    ("shock", "Shock sensor"),
    ("key.power", "Power key"),
    ("key.right", "Right key"),
    ("key.left", "Left key"),
    ("key.down", "Down key"),
    ("key.up", "Up key"),
    ("key.c", "C key"),
    ("key.b", "B key"),
    ("key.a", "A key"),
    ("unused.0", "Unused"),
    ("unused.1", "Unused"),
    ("unused.2", "Unused"),
    ("cart", "Cartridge"),
];

/// The two bytes at `$2100`.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Marker {
    /// `MN`, as licensed cartridges carry.
    Mn,
    /// `PM`, as the homebrew documentation gives it.
    Pm,
    /// Anything else, attached; the BIOS does not check it.
    Other([u8; 2]),
}

impl Marker {
    /// The marker two bytes name.
    #[must_use]
    pub fn from_bytes(b: [u8; 2]) -> Marker {
        match &b {
            b"MN" => Marker::Mn,
            b"PM" => Marker::Pm,
            _ => Marker::Other(b),
        }
    }
}

/// One vector slot: six bytes of code the CPU jumps into.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Vector {
    /// The slot's index in [`VECTORS`].
    pub index: usize,
    /// The slot's bus address.
    pub addr: u32,
    /// The slot's six code bytes.
    pub code: [u8; 6],
}

impl Vector {
    /// The slot's short key.
    #[must_use]
    pub fn key(&self) -> &'static str {
        VECTORS[self.index].0
    }

    /// Whether the slot holds only filler (all `$00` or all `$FF`), as a
    /// slot whose interrupt is never enabled may.
    #[must_use]
    pub fn is_blank(&self) -> bool {
        self.code.iter().all(|&b| b == 0) || self.code.iter().all(|&b| b == 0xFF)
    }
}

/// A decoded header with the image layout.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Header {
    /// The marker at `$2100`.
    pub marker: Marker,
    /// The 27 vector slots from `$2102`.
    pub vectors: Vec<Vector>,
    /// The game code at `$21AC`, four ASCII bytes, trimmed.
    pub code: String,
    /// The title at `$21B0`, twelve bytes, zero padded, trimmed.
    pub title: String,
    /// The two bytes at `$21BC` (`2P` on most images).
    pub tag: [u8; 2],
    /// Whether the reserved bytes `$21BE` to `$21CF` are all zero.
    pub reserved_zero: bool,
    /// The image size and mirroring.
    pub layout: Layout,
}

fn text(b: &[u8]) -> String {
    let s: String = b
        .iter()
        .take_while(|&&c| c != 0)
        .map(|&c| {
            if (0x20..0x7F).contains(&c) {
                c as char
            } else {
                ' '
            }
        })
        .collect();
    s.trim().to_string()
}

impl Header {
    /// Parse an image.
    ///
    /// # Errors
    ///
    /// The image ends inside the header, is larger than the bus, or has no
    /// maker string.
    pub fn parse(image: &[u8]) -> Result<Header> {
        let layout = Layout::of(image.len())?;
        let at = |a: u32| a as usize;
        if image[at(0x21A4)..at(0x21AC)] != MAKER {
            return Err(Error::NoMaker);
        }
        let vectors = (0..VECTORS.len())
            .map(|i| {
                let addr = START + 2 + SLOT * i as u32;
                let mut code = [0; 6];
                code.copy_from_slice(&image[at(addr)..at(addr) + 6]);
                Vector {
                    index: i,
                    addr,
                    code,
                }
            })
            .collect();
        Ok(Header {
            marker: Marker::from_bytes([image[at(0x2100)], image[at(0x2101)]]),
            vectors,
            code: text(&image[at(0x21AC)..at(0x21B0)]),
            title: text(&image[at(0x21B0)..at(0x21BC)]),
            tag: [image[at(0x21BC)], image[at(0x21BD)]],
            reserved_zero: image[at(0x21BE)..at(END)].iter().all(|&b| b == 0),
            layout,
        })
    }

    /// The reset slot.
    #[must_use]
    pub fn reset(&self) -> &Vector {
        &self.vectors[0]
    }
}
