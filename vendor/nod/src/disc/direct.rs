use std::{
    io,
    io::{BufRead, Seek, SeekFrom},
};

use zerocopy::FromZeros;

use crate::{
    Result,
    disc::SECTOR_SIZE,
    io::block::{Block, BlockReader},
    read::{PartitionMeta, PartitionReader},
    util::impl_read_for_bufread,
};


/// Simplified disc reader that uses a block reader directly.
///
/// This is used to read disc and partition metadata before we can construct a full disc reader.
pub struct DirectDiscReader {
    io: Box<dyn BlockReader>,
    block: Block,
    block_buf: Box<[u8]>,
    pos: u64,
}

impl Clone for DirectDiscReader {
    fn clone(&self) -> Self {
        Self {
            io: self.io.clone(),
            block: Block::default(),
            block_buf: <[u8]>::new_box_zeroed_with_elems(self.block_buf.len()).unwrap(),
            pos: 0,
        }
    }
}

impl DirectDiscReader {
    pub fn new(inner: Box<dyn BlockReader>) -> Result<Box<Self>> {
        let block_size = inner.block_size() as usize;
        Ok(Box::new(Self {
            io: inner,
            block: Block::default(),
            block_buf: <[u8]>::new_box_zeroed_with_elems(block_size)?,
            pos: 0,
        }))
    }

    pub fn into_inner(self) -> Box<dyn BlockReader> { self.io }
}

impl BufRead for DirectDiscReader {
    fn fill_buf(&mut self) -> io::Result<&[u8]> {
        // Read new block if necessary
        let sector = (self.pos / SECTOR_SIZE as u64) as u32;
        if !self.block.contains(sector) {
            self.block = self.io.read_block(self.block_buf.as_mut(), sector)?;
        }
        self.block.data(self.block_buf.as_ref(), self.pos)
    }

    #[inline]
    fn consume(&mut self, amt: usize) { self.pos += amt as u64; }
}

impl_read_for_bufread!(DirectDiscReader);

impl Seek for DirectDiscReader {
    fn seek(&mut self, pos: SeekFrom) -> io::Result<u64> {
        self.pos = match pos {
            SeekFrom::Start(v) => v,
            SeekFrom::End(_) => {
                return Err(io::Error::new(
                    io::ErrorKind::Unsupported,
                    "DirectDiscReader: SeekFrom::End is not supported",
                ));
            }
            SeekFrom::Current(v) => self.pos.saturating_add_signed(v),
        };
        Ok(self.pos)
    }

    fn stream_position(&mut self) -> io::Result<u64> { Ok(self.pos) }
}

impl PartitionReader for DirectDiscReader {
    fn is_wii(&self) -> bool { unimplemented!() }

    fn meta(&mut self) -> Result<PartitionMeta> { unimplemented!() }
}
