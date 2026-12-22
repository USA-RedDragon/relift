use super::ID_SIZE;
use std::fs::File;
use std::io;

pub(super) fn identity(file: &File) -> io::Result<[u8; ID_SIZE]> {
    let mut bytes = [0; ID_SIZE];
    bytes[..8].copy_from_slice(&file.metadata()?.len().to_le_bytes());
    Ok(bytes)
}
