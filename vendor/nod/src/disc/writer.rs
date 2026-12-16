use std::{
    io,
    io::{BufRead, Read},
};

use bytes::{Bytes, BytesMut};
use dyn_clone::DynClone;

use crate::{
    Result, ResultContext,
    common::PartitionInfo, disc::reader::DiscReader, util::lfg::LaggedFibonacci,
    write::{DataCallback, DiscFinalization, DiscWriterWeight, ProcessOptions},
};

/// A trait for writing disc images.
pub trait DiscWriter: DynClone {
    /// Processes the disc writer to completion.
    ///
    /// The data callback will be called, in order, for each block of data to write to the output
    /// file. The callback should write all data before returning, or return an error if writing
    /// fails.
    fn process(
        &self,
        data_callback: &mut DataCallback,
        options: &ProcessOptions,
    ) -> Result<DiscFinalization>;

    /// Returns the progress upper bound for the disc writer.
    ///
    /// For most formats, this has no relation to the written disc size, but can be used to display
    /// progress.
    fn progress_bound(&self) -> u64;

    /// Returns the weight of the disc writer.
    ///
    /// This can help determine the number of threads to dedicate for output processing, and may
    /// differ based on the format's configuration, such as whether compression is enabled.
    fn weight(&self) -> DiscWriterWeight;
}

dyn_clone::clone_trait_object!(DiscWriter);

#[derive(Default)]
pub struct BlockResult<T> {
    /// Input block index
    pub block_idx: u32,
    /// Input disc data (before processing)
    pub disc_data: Bytes,
    /// Output block data (after processing). If None, the disc data is used.
    pub block_data: Bytes,
    /// Output metadata
    pub meta: T,
}

pub trait BlockProcessor: Clone + Send {
    type BlockMeta;

    fn process_block(&mut self, block_idx: u32) -> io::Result<BlockResult<Self::BlockMeta>>;
}

pub fn read_block(reader: &mut DiscReader, block_size: usize) -> io::Result<(Bytes, Bytes)> {
    let initial_block = reader.fill_buf_internal()?;
    if initial_block.len() >= block_size {
        // Happy path: we have a full block that we can cheaply slice
        let data = initial_block.slice(0..block_size);
        reader.consume(block_size);
        return Ok((data.clone(), data));
    } else if initial_block.is_empty() {
        return Err(io::Error::from(io::ErrorKind::UnexpectedEof));
    }
    reader.consume(initial_block.len());

    // Combine smaller blocks into a new buffer
    let mut buf = BytesMut::zeroed(block_size);
    let mut len = initial_block.len();
    buf[..len].copy_from_slice(initial_block.as_ref());
    drop(initial_block);
    while len < block_size {
        let read = reader.read(&mut buf[len..])?;
        if read == 0 {
            break;
        }
        len += read;
    }
    // The block data is full size, padded with zeroes
    let block_data = buf.freeze();
    // The disc data is the actual data read, without padding
    let disc_data = block_data.slice(0..len);
    Ok((block_data, disc_data))
}

/// Process blocks in parallel, ensuring that they are written in order.
#[cfg_attr(not(feature = "threading"), inline)]
pub(crate) fn par_process<P, T>(
    mut processor: P,
    block_count: u32,
    #[cfg(feature = "threading")] num_threads: usize,
    mut callback: impl FnMut(BlockResult<T>) -> Result<()>,
) -> Result<()>
where
    T: Send,
    P: BlockProcessor<BlockMeta = T>,
{
    #[cfg(feature = "threading")]
    if num_threads > 0 {
        return std::thread::scope(|s| {
            use std::collections::VecDeque;

            use crate::Error;

            let (block_tx, block_rx) = crossbeam_channel::bounded(block_count as usize);
            for block_idx in 0..block_count {
                block_tx.send(block_idx).unwrap();
            }
            drop(block_tx); // Disconnect channel

            let (result_tx, result_rx) = crossbeam_channel::bounded(0);

            // Spawn threads to process blocks
            for _ in 0..num_threads - 1 {
                let block_rx = block_rx.clone();
                let result_tx = result_tx.clone();
                let mut processor = processor.clone();
                s.spawn(move || {
                    while let Ok(block_idx) = block_rx.recv() {
                        let result = processor
                            .process_block(block_idx)
                            .with_context(|| format!("Failed to process block {block_idx}"));
                        let failed = result.is_err(); // Stop processing if an error occurs
                        if result_tx.send(result).is_err() || failed {
                            break;
                        }
                    }
                });
            }

            // Last iteration moves instead of cloning
            s.spawn(move || {
                while let Ok(block_idx) = block_rx.recv() {
                    let result = processor
                        .process_block(block_idx)
                        .with_context(|| format!("Failed to process block {block_idx}"));
                    let failed = result.is_err(); // Stop processing if an error occurs
                    if result_tx.send(result).is_err() || failed {
                        break;
                    }
                }
            });

            // Main thread processes results
            let mut current_block = 0;
            let mut out_of_order = VecDeque::<BlockResult<T>>::new();
            while let Ok(result) = result_rx.recv() {
                let result = result?;
                if result.block_idx == current_block {
                    callback(result)?;
                    current_block += 1;
                    // Check if any out of order blocks can be written
                    while out_of_order.front().is_some_and(|r| r.block_idx == current_block) {
                        callback(out_of_order.pop_front().unwrap())?;
                        current_block += 1;
                    }
                } else {
                    // Insert sorted
                    match out_of_order.binary_search_by_key(&result.block_idx, |r| r.block_idx) {
                        Ok(idx) => Err(Error::Other(format!("Unexpected duplicate block {idx}")))?,
                        Err(idx) => out_of_order.insert(idx, result),
                    }
                }
            }

            Ok(())
        });
    }

    // Fall back to single-threaded processing
    for block_idx in 0..block_count {
        let block = processor
            .process_block(block_idx)
            .with_context(|| format!("Failed to process block {block_idx}"))?;
        callback(block)?;
    }
    Ok(())
}

/// The determined block type.
pub enum CheckBlockResult {
    Normal,
    Zeroed,
    Junk,
}

/// Check if a block is zeroed or junk data.
#[allow(clippy::too_many_arguments)]
pub(crate) fn check_block(
    buf: &[u8],
    _scratch: &mut [u8],
    input_position: u64,
    _partition_info: &[PartitionInfo],
    lfg: &mut LaggedFibonacci,
    disc_id: [u8; 4],
    disc_num: u8,
    _scrub_update_partition: bool,
) -> io::Result<CheckBlockResult> {
    if buf.iter().all(|&b| b == 0) {
        return Ok(CheckBlockResult::Zeroed);
    }
    if lfg.check_sector_chunked(buf, disc_id, disc_num, input_position) == buf.len() {
        return Ok(CheckBlockResult::Junk);
    }
    Ok(CheckBlockResult::Normal)
}
