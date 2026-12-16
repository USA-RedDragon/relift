//! Read the logical DATA partition directly from WIA/RVZ groups. No raw
//! sector reconstruction, tickets, hashes or cryptographic operations.
use super::*;
use crate::io::split::SplitFileReader;
use std::{io::Read, path::Path};

/// A seekable stream of already-plaintext 31 KiB sector payloads.
pub struct WiiPartition {
    reader: Box<BlockReaderWIA>,
    first: u32,
    len: u64,
    pos: u64,
    group: Vec<u8>,
    cached: std::ops::Range<u64>,
}

fn invalid() -> io::Error {
    io::Error::new(
        io::ErrorKind::InvalidData,
        "invalid or missing Wii DATA partition in WIA/RVZ; extract with your own tool",
    )
}

impl WiiPartition {
    /// Return None for a GameCube container. This is separate from DiscReader,
    /// which must never present Wii partition bytes as a raw ISO.
    pub fn open(path: &Path) -> Result<Option<Self>> {
        let mut reader = BlockReaderWIA::load(Box::new(SplitFileReader::new(path)?), true)?;
        if reader.disc.disc_type.get() == 1 {
            return Ok(None);
        }
        let mut group = vec![0; reader.block_size() as usize];
        let (first, sectors) =
            data_partition(&mut reader, &mut group).context("locating Wii game data")?;
        Ok(Some(Self {
            reader,
            first,
            len: u64::from(sectors) * SECTOR_DATA_SIZE as u64,
            pos: 0,
            group,
            cached: 0..0,
        }))
    }
}

/// Only read the raw sector containing the partition table. The game
/// partition's payload starts after its raw metadata, before the next
/// partition. WIA descriptors may be in a different order than the table.
fn data_partition(reader: &mut BlockReaderWIA, group: &mut [u8]) -> io::Result<(u32, u32)> {
    let block = reader.read_block(group, 8)?;
    if !matches!(block.kind, BlockKind::Raw) || !block.contains(8) {
        return Err(invalid());
    }
    let offset = (8 - block.sector) as usize * SECTOR_SIZE;
    let sector = group
        .get(offset..offset + SECTOR_SIZE)
        .ok_or_else(invalid)?;
    let word = |at: usize| -> io::Result<u32> {
        let bytes = sector.get(at..at + 4).ok_or_else(invalid)?;
        Ok(u32::from_be_bytes(bytes.try_into().map_err(|_| invalid())?))
    };
    let mut entries = Vec::new();
    for i in (0..32).step_by(8) {
        let count = word(i)?;
        if count == 0 {
            continue;
        }
        if count > 1024 {
            return Err(invalid());
        }
        let base = word(i + 4)?
            .checked_sub(0x10000)
            .filter(|&n| n < 0x2000)
            .ok_or_else(invalid)? as usize
            * 4;
        for j in 0..count as usize {
            let at = base + j * 8;
            entries.push((u64::from(word(at)?) * 4, word(at + 4)?));
        }
    }
    entries.sort_unstable();
    let index = entries
        .iter()
        .position(|&(_, kind)| kind == 0)
        .ok_or_else(invalid)?;
    let start = entries[index].0;
    let end = entries
        .get(index + 1)
        .map_or(reader.header.iso_file_size.get(), |e| e.0);
    for part in reader.partitions.iter() {
        let [a, b] = &part.partition_data;
        let first = a.start_sector();
        if u64::from(first) * SECTOR_SIZE as u64 > start
            && u64::from(first) * (SECTOR_SIZE as u64) < end
        {
            let n = a.num_sectors.get() + b.num_sectors.get();
            if n == 0 || u64::from(first + n) * SECTOR_SIZE as u64 > end {
                return Err(invalid());
            }
            return Ok((first, n));
        }
    }
    Err(invalid())
}

impl Seek for WiiPartition {
    fn seek(&mut self, to: SeekFrom) -> io::Result<u64> {
        self.pos = match to {
            SeekFrom::Start(p) => Some(p),
            SeekFrom::Current(d) => self.pos.checked_add_signed(d),
            SeekFrom::End(d) => self.len.checked_add_signed(d),
        }
        .ok_or_else(invalid)?;
        Ok(self.pos)
    }
}

impl Read for WiiPartition {
    fn read(&mut self, buf: &mut [u8]) -> io::Result<usize> {
        if self.pos >= self.len || buf.is_empty() {
            return Ok(0);
        }
        if !self.cached.contains(&self.pos) {
            self.cached = 0..0;
            let sector = self.first + (self.pos / SECTOR_DATA_SIZE as u64) as u32;
            let block = self.reader.read_block(&mut self.group, sector)?;
            match block.kind {
                BlockKind::Zero => self.group.fill(0),
                BlockKind::PartDecrypted { hash_block: false } => {}
                _ => return Err(invalid()),
            }
            if !block.contains(sector) || block.sector < self.first {
                return Err(invalid());
            }
            let start = u64::from(block.sector - self.first) * SECTOR_DATA_SIZE as u64;
            self.cached = start
                ..self
                    .len
                    .min(start + u64::from(block.count) * SECTOR_DATA_SIZE as u64);
        }
        let start = (self.pos - self.cached.start) as usize;
        let n = buf.len().min((self.cached.end - self.pos) as usize);
        buf[..n].copy_from_slice(&self.group[start..start + n]);
        self.pos += n as u64;
        Ok(n)
    }
}
