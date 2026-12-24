//! Static evidence read from the bytes of an image: the absolute-addressed
//! memory operations, the zero-page stores of the 3F and 3E schemes and the
//! targets of `JSR` and `JMP`. This is a byte scan, not a disassembly, so
//! data can add stray hits; the detector asks for repeated hits.

use std::collections::BTreeMap;

const READ_OPS: [u8; 18] = [
    0xAD, 0xAE, 0xAC, 0xBD, 0xB9, 0xBE, 0xBC, 0x2C, 0xCD, 0xEC, 0xCC, 0x0D, 0x2D, 0x4D, 0x6D, 0xED,
    0xDD, 0xD9,
];
const WRITE_OPS: [u8; 5] = [0x8D, 0x8E, 0x8C, 0x9D, 0x99];
const ZP_STORE_OPS: [u8; 3] = [0x85, 0x86, 0x84];
const JUMP_OPS: [u8; 2] = [0x20, 0x4C];

/// The evidence of one image.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Evidence {
    /// Absolute-addressed accesses by 13-bit address (the 2600 bus has 13
    /// address lines), reads and writes together.
    pub accesses: BTreeMap<u16, u32>,
    /// Absolute-addressed writes by 13-bit address.
    pub writes: BTreeMap<u16, u32>,
    /// Stores to `$3F` (zero-page or absolute).
    pub store_3f: u32,
    /// Stores to `$3E` (zero-page or absolute).
    pub store_3e: u32,
    /// `JSR` and `JMP` targets by high nibble of the 16-bit address.
    pub jump_nibbles: [u32; 16],
}

impl Evidence {
    /// Scan `rom`.
    #[must_use]
    pub fn scan(rom: &[u8]) -> Evidence {
        let mut e = Evidence::default();
        let mut i = 0;
        while i < rom.len() {
            let op = rom[i];
            if ZP_STORE_OPS.contains(&op)
                && let Some(&z) = rom.get(i + 1)
            {
                e.store(u16::from(z));
            }
            if i + 2 < rom.len() {
                let addr = u16::from_le_bytes([rom[i + 1], rom[i + 2]]);
                let write = WRITE_OPS.contains(&op);
                if write || READ_OPS.contains(&op) {
                    let a = addr & 0x1FFF;
                    *e.accesses.entry(a).or_insert(0) += 1;
                    if write {
                        *e.writes.entry(a).or_insert(0) += 1;
                        e.store(addr);
                    }
                }
                if JUMP_OPS.contains(&op) {
                    e.jump_nibbles[usize::from(addr >> 12)] += 1;
                }
            }
            i += 1;
        }
        e
    }

    fn store(&mut self, addr: u16) {
        match addr {
            0x3F => self.store_3f += 1,
            0x3E => self.store_3e += 1,
            _ => {}
        }
    }

    /// The accesses to the addresses in `range`.
    #[must_use]
    pub fn access_hits(&self, range: std::ops::RangeInclusive<u16>) -> u32 {
        self.accesses.range(range).map(|(_, n)| n).sum()
    }

    /// The writes to the addresses in `range`.
    #[must_use]
    pub fn write_hits(&self, range: std::ops::RangeInclusive<u16>) -> u32 {
        self.writes.range(range).map(|(_, n)| n).sum()
    }

    /// The accesses of each address in `range`, as (distinct addresses
    /// hit, total hits).
    #[must_use]
    pub fn spread(&self, range: std::ops::RangeInclusive<u16>) -> (u32, u32) {
        let mut distinct = 0;
        let mut hits = 0;
        for (_, n) in self.accesses.range(range) {
            distinct += 1;
            hits += n;
        }
        (distinct, hits)
    }
}
