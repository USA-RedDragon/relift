//! The 64 KiB bus as discovery sees it: the cartridge at `0x0000-0x7FFF`
//! (two banks for a 64 KiB image), the system ROM at `0xE000-0xFFFF` when
//! the user supplies one, RAM at `0xC800-0xCFFF` and nothing fixed
//! anywhere else.

use relift_cpu_m6809::{M6809, Options, SyncPolicy};
use relift_ir::{AddrClass, IoMap, IoRange};
use relift_vectrex_formats::rom::BASE;
use relift_vectrex_formats::{Banking, Cartridge, Error, SystemRom};

/// One bank's window.
pub const WINDOW: u16 = 0x8000;

/// The first RAM address.
pub const RAM_FIRST: u16 = 0xC800;

/// The last RAM address; the 1 KiB of RAM is mirrored through it.
pub const RAM_LAST: u16 = 0xCFFF;

/// The RAM's size.
pub const RAM_LEN: u16 = 0x400;

/// The VIA's first address; its registers repeat every 16 bytes.
pub const VIA_FIRST: u16 = 0xD000;

/// The VIA's last address, where its mirror ends (RAM shares `0xD800`).
pub const VIA_LAST: u16 = 0xDFFF;

/// The bank the console starts in.
pub const FIRST_BANK: u8 = 0;

/// A code address: the bank (zero unless the address is in the cartridge
/// window of a PB6-banked image) and the address.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub struct Loc {
    /// The bank.
    pub bank: u8,
    /// The address.
    pub addr: u16,
}

/// The offset in RAM of `addr`, when it is in RAM.
#[must_use]
pub fn ram_offset(addr: u16) -> Option<u16> {
    (RAM_FIRST..=RAM_LAST)
        .contains(&addr)
        .then(|| (addr - RAM_FIRST) % RAM_LEN)
}

/// The fixed bytes of the bus.
#[derive(Clone, Debug)]
pub struct Image {
    cart: Vec<u8>,
    rom: Option<Vec<u8>>,
    /// How the cartridge maps.
    pub banking: Banking,
    /// Where the executive enters each bank's code: bank and address.
    pub entries: Vec<Loc>,
    /// The system ROM's vectors (SWI3, SWI2, FIRQ, IRQ, SWI, NMI, RESET),
    /// when there is a system ROM.
    pub vectors: Option<[u16; 7]>,
}

impl Image {
    /// The bus with the cartridge `cart` and the user's system ROM
    /// `system`, when given.
    ///
    /// # Errors
    ///
    /// The cartridge or the system ROM does not read.
    pub fn new(cart: &[u8], system: Option<&[u8]>) -> Result<Image, Error> {
        let c = Cartridge::parse(cart)?;
        let rom = system.map(SystemRom::parse).transpose()?;
        let entries = c
            .headers
            .iter()
            .enumerate()
            .map(|(i, h)| Loc {
                bank: i as u8,
                addr: h.code_start,
            })
            .collect();
        Ok(Image {
            cart: cart.to_vec(),
            rom: system.map(<[u8]>::to_vec),
            banking: c.banking,
            entries,
            vectors: rom.map(|r| r.vectors),
        })
    }

    /// Whether the cartridge is two banks.
    #[must_use]
    pub fn banked(&self) -> bool {
        self.banking == Banking::Pb6
    }

    /// Whether a system ROM was supplied.
    #[must_use]
    pub fn has_system(&self) -> bool {
        self.rom.is_some()
    }

    /// The number of banks.
    #[must_use]
    pub fn banks(&self) -> u8 {
        if self.banked() { 2 } else { 1 }
    }

    /// The location of `addr` when `bank` is selected: the bank only counts
    /// in the cartridge window of a banked image.
    #[must_use]
    pub fn loc(&self, bank: Option<u8>, addr: u16) -> Option<Loc> {
        if self.banked() && addr < WINDOW {
            bank.map(|bank| Loc { bank, addr })
        } else {
            Some(Loc { bank: 0, addr })
        }
    }

    /// The byte at `loc`, when no write can change it.
    #[must_use]
    pub fn fixed(&self, loc: Loc) -> Option<u8> {
        let a = usize::from(loc.addr);
        if loc.addr < WINDOW {
            if self.banked() {
                return self.cart.get(usize::from(loc.bank) * 0x8000 + a).copied();
            }
            let n = self.cart.len();
            return if n.is_power_of_two() {
                self.cart.get(a % n).copied()
            } else {
                self.cart.get(a).copied()
            };
        }
        if loc.addr >= BASE {
            return self
                .rom
                .as_ref()
                .and_then(|r| r.get(a - usize::from(BASE)))
                .copied();
        }
        None
    }

    /// Up to five fixed bytes from `loc`, stopping at the first that is not.
    #[must_use]
    pub fn window(&self, loc: Loc) -> Vec<u8> {
        (0..5u16)
            .map_while(|i| {
                loc.addr
                    .checked_add(i)
                    .and_then(|addr| self.fixed(Loc { addr, ..loc }))
            })
            .collect()
    }
}

/// The address map the lifter classifies accesses with. RAM is memory for
/// reads and writes (its mirror above `0xCC00` and the VIA are devices, so
/// the runtime folds the mirror); the cartridge window and the system ROM
/// are memory to read, except that a banked cartridge's reads are the
/// runtime's (PB6 picks the half), and writes there and everything else are
/// the machine's.
#[must_use]
pub fn io_map(banked: bool) -> IoMap {
    let r = |first: u16, last: u16, read: AddrClass, write: AddrClass| IoRange {
        first: u64::from(first),
        last: u64::from(last),
        read,
        write,
    };
    let read = if banked {
        AddrClass::Device
    } else {
        AddrClass::Memory
    };
    IoMap {
        ranges: vec![
            r(0, WINDOW - 1, read, AddrClass::Device),
            r(
                RAM_FIRST,
                RAM_FIRST + RAM_LEN - 1,
                AddrClass::Memory,
                AddrClass::Memory,
            ),
            r(BASE, 0xFFFF, AddrClass::Memory, AddrClass::Device),
        ],
        default: AddrClass::Device,
    }
}

/// The frontend over the console's map.
#[must_use]
pub fn frontend(banked: bool) -> M6809 {
    M6809 {
        map: io_map(banked),
        sync: SyncPolicy::IoStores,
    }
}

/// The lift options discovery and the guest share.
#[must_use]
pub fn options(banked: bool) -> Options {
    Options {
        map: io_map(banked),
        sync: SyncPolicy::IoStores,
    }
}
