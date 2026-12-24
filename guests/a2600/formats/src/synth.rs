//! Synthetic cartridge images for tests and tools; never game data.

/// Build an image of `len` bytes whose bank-count-many banks each start with
/// a distinct filler byte, with `code` (a byte string) written at offset
/// `at` in the last 4 KiB window's start (`at` is a file offset).
#[must_use]
pub fn image(len: usize, patches: &[(usize, &[u8])]) -> Vec<u8> {
    let mut rom: Vec<u8> = (0..len).map(|i| (i * 7 + i / 256) as u8 | 0x01).collect();
    for (at, bytes) in patches {
        rom[*at..*at + bytes.len()].copy_from_slice(bytes);
    }
    rom
}

/// `LDA abs` (`$AD`).
#[must_use]
pub fn lda(addr: u16) -> [u8; 3] {
    [0xAD, addr as u8, (addr >> 8) as u8]
}

/// `STA abs` (`$8D`).
#[must_use]
pub fn sta(addr: u16) -> [u8; 3] {
    [0x8D, addr as u8, (addr >> 8) as u8]
}

/// `STA zp` (`$85`).
#[must_use]
pub fn sta_zp(addr: u8) -> [u8; 2] {
    [0x85, addr]
}

/// `BIT abs` (`$2C`).
#[must_use]
pub fn bit(addr: u16) -> [u8; 3] {
    [0x2C, addr as u8, (addr >> 8) as u8]
}

/// `JSR abs` (`$20`).
#[must_use]
pub fn jsr(addr: u16) -> [u8; 3] {
    [0x20, addr as u8, (addr >> 8) as u8]
}

/// An image with all bytes `$00`, so no opcode reads as an access, and the
/// patches written in.
#[must_use]
pub fn blank(len: usize, patches: &[(usize, &[u8])]) -> Vec<u8> {
    let mut rom = vec![0u8; len];
    for (at, bytes) in patches {
        rom[*at..*at + bytes.len()].copy_from_slice(bytes);
    }
    rom
}
