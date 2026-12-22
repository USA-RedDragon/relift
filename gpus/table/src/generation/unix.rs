use super::ID_SIZE;
use std::fs::File;
use std::io;
use std::os::unix::fs::MetadataExt;

pub(super) fn identity(file: &File) -> io::Result<[u8; ID_SIZE]> {
    let meta = file.metadata()?;
    let mut bytes = [0; ID_SIZE];
    bytes[..8].copy_from_slice(&meta.len().to_le_bytes());
    bytes[8..16].copy_from_slice(&meta.dev().to_le_bytes());
    bytes[16..24].copy_from_slice(&meta.ino().to_le_bytes());
    bytes[24..32].copy_from_slice(&meta.mtime().to_le_bytes());
    bytes[32..40].copy_from_slice(&meta.mtime_nsec().to_le_bytes());
    bytes[40..48].copy_from_slice(&meta.ctime().to_le_bytes());
    bytes[48..56].copy_from_slice(&meta.ctime_nsec().to_le_bytes());
    Ok(bytes)
}
