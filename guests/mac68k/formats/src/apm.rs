//! The Apple Partition Map, read with `part-tables`.

use crate::error::{Error, Result};

/// One partition of a map.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Partition {
    /// The partition name (`pmPartName`).
    pub name: String,
    /// The type, such as `Apple_HFS` (`pmParType`).
    pub kind: String,
    /// The first byte of the partition in the disk.
    pub start: u64,
    /// The size in bytes.
    pub size: u64,
    /// The status word (`pmPartStatus`).
    pub status: u32,
}

/// The partitions of a disk image.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Map {
    /// The block size from the driver descriptor, normally 512.
    pub block_size: u16,
    /// The total blocks the driver descriptor states.
    pub block_count: u32,
    /// Whether the driver descriptor record was present.
    pub ddr_present: bool,
    /// The number of device drivers the descriptor lists.
    pub driver_count: u16,
    /// Every entry, the map's own entry included.
    pub partitions: Vec<Partition>,
}

/// Whether the bytes start with a driver descriptor record, `ER`.
pub fn has_driver_descriptor(disk: &[u8]) -> bool {
    disk.get(..2) == Some(b"ER")
}

/// Read the map of a disk image.
///
/// # Errors
///
/// The image has no valid partition map.
pub fn read(disk: &[u8]) -> Result<Map> {
    use crate::util::{be16, be32};

    let descriptor = disk
        .get(..512)
        .ok_or(Error::Truncated("driver descriptor"))?;
    let driver_count = be16(descriptor, 16, "driver descriptor")?;
    if usize::from(driver_count) > (descriptor.len() - 18) / 8 {
        return Err(Error::Malformed("invalid driver descriptor table".into()));
    }
    let ddr = part_tables::apm::DriverDescriptorRecord::parse(descriptor)
        .map_err(|e| Error::Malformed(e.to_string()))?;
    let stride = usize::from(ddr.block_size);
    if stride < 512 || !stride.is_multiple_of(512) {
        return Err(Error::Malformed("invalid partition map block size".into()));
    }
    let first = disk
        .get(stride..)
        .ok_or(Error::Truncated("partition map"))?;
    let count = be32(first, 4, "partition map")? as usize;
    if count == 0 || count >= disk.len() / stride {
        return Err(Error::Malformed("invalid partition map entry count".into()));
    }
    let string = |field: &[u8]| {
        String::from_utf8_lossy(field.split(|&b| b == 0).next().unwrap_or_default()).into_owned()
    };
    let mut partitions = Vec::with_capacity(count);
    for block in disk.chunks_exact(stride).skip(1).take(count) {
        if !block.starts_with(b"PM") || be32(block, 4, "partition map")? as usize != count {
            return Err(Error::Malformed("invalid partition map entry".into()));
        }
        let start = u64::from(be32(block, 8, "partition map")?) * stride as u64;
        let size = u64::from(be32(block, 12, "partition map")?) * stride as u64;
        if start + size > disk.len() as u64 {
            return Err(Error::Malformed(
                "partition extends past the disk image".into(),
            ));
        }
        partitions.push(Partition {
            name: string(&block[16..48]),
            kind: string(&block[48..80]),
            start,
            size,
            status: be32(block, 88, "partition map")?,
        });
    }
    Ok(Map {
        block_size: ddr.block_size,
        block_count: ddr.block_count,
        ddr_present: true,
        driver_count,
        partitions,
    })
}
