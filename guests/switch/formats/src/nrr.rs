#![doc = "NRO registration records (NRR0)."]

use crate::bytes::{slice, to_usize, u32_at, u64_at};
use crate::error::{Result, malformed};

#[doc = "An NRR's declared program and NRO digests, without signature authentication."]
#[derive(Debug, PartialEq, Eq)]
pub struct Nrr {
    #[doc = "The program the record names."]
    pub program_id: u64,
    #[doc = "The registered SHA-256 digests in file order."]
    pub hashes: Vec<[u8; 32]>,
}

impl Nrr {
    #[doc = "Read one registration record.\n\n# Errors\n\nMalformed header or hash table."]
    pub fn parse(bytes: &[u8]) -> Result<Self> {
        if !bytes.starts_with(b"NRR0") {
            return malformed("NRR: bad magic");
        }
        let base = match slice(bytes, 5, 3, "NRR")? {
            [0, 0, 0] => 0x330,
            [1, 1, 0] => 0x4b0,
            _ => return malformed("NRR: unknown header layout"),
        };
        let program_id = u64_at(bytes, base, "NRR")?;
        if u32_at(bytes, base + 8, "NRR")? as usize != bytes.len() {
            return malformed("NRR: declared size does not match the file");
        }
        let offset = u32_at(bytes, base + 0x10, "NRR")? as usize;
        if offset < base + 0x20 {
            return malformed("NRR: hash table overlaps the header");
        }
        let count = u32_at(bytes, base + 0x14, "NRR")?;
        let len = to_usize(u64::from(count) * 32, "NRR hashes")?;
        let hashes = slice(bytes, offset, len, "NRR hashes")?
            .as_chunks::<32>()
            .0
            .to_vec();
        Ok(Self { program_id, hashes })
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn record() -> Vec<u8> {
        let mut b = vec![0; 0x1000];
        b[..4].copy_from_slice(b"NRR0");
        b[0x330..0x338].copy_from_slice(&123u64.to_le_bytes());
        b[0x338..0x33c].copy_from_slice(&0x1000u32.to_le_bytes());
        b[0x340..0x344].copy_from_slice(&0x350u32.to_le_bytes());
        b[0x344..0x348].copy_from_slice(&2u32.to_le_bytes());
        b[0x350..0x370].fill(1);
        b[0x370..0x390].fill(2);
        b
    }

    #[test]
    fn extended_record_uses_the_larger_header() {
        let mut b = record();
        b[5..8].copy_from_slice(&[1, 1, 0]);
        b.copy_within(0x330..0x390, 0x4b0);
        b[0x330..0x390].fill(0);
        b[0x4c0..0x4c4].copy_from_slice(&0x4d0u32.to_le_bytes());
        assert_eq!(
            Nrr::parse(&b).expect("extended"),
            Nrr::parse(&record()).expect("standard")
        );
    }

    #[test]
    fn rejects_invalid_headers_and_hash_ranges() {
        for (at, word) in [
            (0, 0u32),
            (4, 0x200),
            (0x338, 0x800),
            (0x340, 0x330),
            (0x340, 0xff0),
            (0x344, u32::MAX),
        ] {
            let mut b = record();
            b[at..at + 4].copy_from_slice(&word.to_le_bytes());
            assert!(Nrr::parse(&b).is_err(), "accepted field at {at:#x}");
        }
        assert!(Nrr::parse(&record()[..0x347]).is_err());
    }

    #[test]
    fn reads_program_and_only_listed_hashes() {
        let nrr = Nrr::parse(&record()).expect("parse");
        assert_eq!(nrr.program_id, 123);
        assert_eq!(nrr.hashes, [[1; 32], [2; 32]]);
    }
}
