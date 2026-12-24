//! Synthetic images for tests and tools; never game data.

/// An image of `len` zero bytes with `patches` (file offset, bytes) written in.
#[must_use]
pub fn blank(len: usize, patches: &[(usize, &[u8])]) -> Vec<u8> {
    let mut rom = vec![0u8; len];
    for (at, bytes) in patches {
        rom[*at..*at + bytes.len()].copy_from_slice(bytes);
    }
    rom
}

/// An image of `len` bytes of a position-dependent pattern, with `patches`.
#[must_use]
pub fn pattern(len: usize, patches: &[(usize, &[u8])]) -> Vec<u8> {
    let mut rom: Vec<u8> = (0..len).map(|i| (i * 7 + i / 256) as u8 | 0x01).collect();
    for (at, bytes) in patches {
        rom[*at..*at + bytes.len()].copy_from_slice(bytes);
    }
    rom
}

/// `JSR abs`.
#[must_use]
pub fn jsr(addr: u16) -> [u8; 3] {
    [0x20, addr as u8, (addr >> 8) as u8]
}

/// `JMP abs`.
#[must_use]
pub fn jmp(addr: u16) -> [u8; 3] {
    [0x4C, addr as u8, (addr >> 8) as u8]
}

/// `LDA abs`.
#[must_use]
pub fn lda(addr: u16) -> [u8; 3] {
    [0xAD, addr as u8, (addr >> 8) as u8]
}

/// `STA abs`.
#[must_use]
pub fn sta(addr: u16) -> [u8; 3] {
    [0x8D, addr as u8, (addr >> 8) as u8]
}
