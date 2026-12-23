//! The MSX `AB` cartridge header and a static guess at the cartridge mapper.

use crate::mapper::{MapperDecision, MapperKind};

/// Length of the header.
pub const LEN: usize = 16;

/// Where the image loads in the CPU address space.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum LoadAddr {
    /// `$0000`: a 48 KiB image spanning pages 0 to 2, header at `$4000`.
    Page0,
    /// `$4000`: page 1.
    Page1,
    /// `$8000`: page 2.
    Page2,
}

impl LoadAddr {
    /// The address.
    #[must_use]
    pub fn addr(self) -> u16 {
        match self {
            LoadAddr::Page0 => 0x0000,
            LoadAddr::Page1 => 0x4000,
            LoadAddr::Page2 => 0x8000,
        }
    }
}

/// A decoded MSX header.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct MsxHeader {
    /// Where the `AB` sits in the image.
    pub offset: usize,
    /// The INIT routine address, 0 when none.
    pub init: u16,
    /// The STATEMENT handler address, 0 when none.
    pub statement: u16,
    /// The DEVICE handler address, 0 when none.
    pub device: u16,
    /// The TEXT (BASIC program) address, 0 when none.
    pub text: u16,
    /// Where the image loads.
    pub load: LoadAddr,
}

impl MsxHeader {
    /// Find and decode the header of `rom`: `AB` at `$0000`, or at `$4000`
    /// of a 48 KiB image that is not `AB` at `$0000`.
    #[must_use]
    pub fn read(rom: &[u8]) -> Option<MsxHeader> {
        let at = |o: usize| rom.get(o..o + LEN).filter(|h| h[0] == b'A' && h[1] == b'B');
        let (offset, h) = if let Some(h) = at(0) {
            (0, h)
        } else if rom.len() == 0xC000 {
            (0x4000, at(0x4000)?)
        } else {
            return None;
        };
        let word = |i: usize| u16::from_le_bytes([h[i], h[i + 1]]);
        let (init, statement, device, text) = (word(2), word(4), word(6), word(8));
        let load = if offset == 0x4000 {
            LoadAddr::Page0
        } else {
            let ptrs: Vec<u16> = [init, statement, device, text]
                .into_iter()
                .filter(|&p| p != 0)
                .collect();
            if !ptrs.is_empty() && ptrs.iter().all(|p| (0x8000..0xC000).contains(p)) {
                LoadAddr::Page2
            } else {
                LoadAddr::Page1
            }
        };
        Some(MsxHeader {
            offset,
            init,
            statement,
            device,
            text,
            load,
        })
    }
}

/// Counts of `ld (nn),a` stores to the bank-register addresses.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct MsxStores {
    /// Stores to `$6000`, shared by Konami, ASCII8 and ASCII16.
    pub a6000: usize,
    /// Stores to `$7000`, shared by Konami SCC, ASCII8 and ASCII16.
    pub a7000: usize,
    /// Konami only: `$8000`, `$A000`.
    pub konami: usize,
    /// Konami SCC only: `$5000`, `$9000`, `$B000`.
    pub scc: usize,
    /// ASCII8 only: `$6800`, `$7800`.
    pub ascii8: usize,
    /// ASCII16 only: `$77FF`.
    pub ascii16: usize,
}

/// Count the stores of each mapper's registers by a byte scan of `rom`.
#[must_use]
pub fn scan_stores(rom: &[u8]) -> MsxStores {
    let mut s = MsxStores::default();
    for w in rom.windows(3) {
        if w[0] != 0x32 {
            continue;
        }
        match u16::from_le_bytes([w[1], w[2]]) {
            0x6000 => s.a6000 += 1,
            0x7000 => s.a7000 += 1,
            0x8000 | 0xA000 => s.konami += 1,
            0x5000 | 0x9000 | 0xB000 => s.scc += 1,
            0x6800 | 0x7800 => s.ascii8 += 1,
            0x77FF => s.ascii16 += 1,
            _ => {}
        }
    }
    s
}

/// Choose the mapper of an MSX image from the stores found. Exclusive
/// addresses decide first (the larger count wins, ties going Konami SCC,
/// ASCII8, ASCII16, Konami); with only shared addresses, stores to both
/// `$6000` and `$7000` mean ASCII16, `$6000` alone means ASCII16 as well.
/// No stores means plain, or ASCII16 above 64 KiB, which cannot be plain.
#[must_use]
pub fn detect(rom: &[u8]) -> (MapperDecision, MsxStores) {
    let s = scan_stores(rom);
    let excl = [
        (MapperKind::KonamiScc, s.scc, "$5000/$9000/$B000"),
        (MapperKind::Ascii8, s.ascii8, "$6800/$7800"),
        (MapperKind::Ascii16, s.ascii16, "$77FF"),
        (MapperKind::Konami, s.konami, "$8000/$A000"),
    ];
    let best = excl
        .iter()
        .fold(None, |b: Option<&(MapperKind, usize, &str)>, e| {
            if e.1 > b.map_or(0, |b| b.1) {
                Some(e)
            } else {
                b
            }
        });
    let shared = s.a6000 + s.a7000;
    let (kind, reason) = if let Some(&(k, n, a)) = best {
        (k, format!("{n} stores to {a}"))
    } else if shared > 0 && rom.len() > 0x8000 {
        (
            MapperKind::Ascii16,
            format!("{shared} stores to $6000/$7000 only"),
        )
    } else if rom.len() > 0x10000 {
        (
            MapperKind::Ascii16,
            "no bank stores seen, over 64 KiB: ASCII16 is assumed".to_owned(),
        )
    } else {
        (
            MapperKind::None,
            format!(
                "no bank stores and {} KiB: plain ROM",
                rom.len().div_ceil(1024)
            ),
        )
    };
    (
        MapperDecision {
            kind,
            reason,
            sega_stores: 0,
            codemasters_stores: 0,
            korea_stores: 0,
        },
        s,
    )
}
