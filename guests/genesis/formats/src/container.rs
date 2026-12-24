//! Raw and interleaved (`.smd`) images.

/// Size of the header a Super Magic Drive copier puts before the ROM.
pub const SMD_HEADER: usize = 512;
/// Size of one interleaved block.
pub const SMD_BLOCK: usize = 16 * 1024;

/// How an image is stored.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Container {
    /// The ROM bytes as the 68000 sees them (`.bin`, `.md`, `.gen`).
    Raw,
    /// A 512-byte copier header, then 16 KiB blocks whose first half holds
    /// the odd bytes and second half the even bytes (`.smd`).
    Smd,
}

impl Container {
    /// A short lowercase name, stable for tool output.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Container::Raw => "raw",
            Container::Smd => "smd",
        }
    }

    /// Decide how `image` is stored. The shape (512 bytes plus whole
    /// blocks) is required; then the copier marker bytes `$AA $BB` at
    /// offset 8, or a `SEGA` system string appearing at `$100` only after
    /// de-interleaving, or the `smd` extension, choose it. A raw image with
    /// `SEGA` at `$100` is never taken for interleaved.
    #[must_use]
    pub fn detect(image: &[u8], extension: Option<&str>) -> Container {
        let shaped =
            image.len() > SMD_HEADER && (image.len() - SMD_HEADER).is_multiple_of(SMD_BLOCK);
        if !shaped || has_sega(image, 0x100) {
            return Container::Raw;
        }
        let marker = image[8] == 0xAA && image[9] == 0xBB;
        let ext = extension
            .map(|e| e.strip_prefix('.').unwrap_or(e))
            .is_some_and(|e| e.eq_ignore_ascii_case("smd"));
        let first = &image[SMD_HEADER..SMD_HEADER + SMD_BLOCK];
        let mut head = [0u8; 4];
        for (i, b) in head.iter_mut().enumerate() {
            *b = deinterleaved_byte(first, 0x100 + i);
        }
        if marker || ext || head == *b"SEGA" {
            Container::Smd
        } else {
            Container::Raw
        }
    }
}

fn has_sega(image: &[u8], at: usize) -> bool {
    image.get(at..at + 4) == Some(b"SEGA")
}

fn deinterleaved_byte(block: &[u8], i: usize) -> u8 {
    let half = SMD_BLOCK / 2;
    if i % 2 == 1 {
        block[i / 2]
    } else {
        block[half + i / 2]
    }
}

/// The ROM bytes of an interleaved image, without its copier header. A
/// trailing partial block is dropped.
#[must_use]
pub fn deinterleave(image: &[u8]) -> Vec<u8> {
    let body = image.get(SMD_HEADER..).unwrap_or(&[]);
    let half = SMD_BLOCK / 2;
    let mut out = Vec::with_capacity(body.len());
    for block in body.as_chunks::<SMD_BLOCK>().0 {
        for i in 0..half {
            out.push(block[half + i]);
            out.push(block[i]);
        }
    }
    out
}

/// The interleaved form of `rom` with a 512-byte copier header; the ROM is
/// padded with zeros to whole blocks.
#[must_use]
pub fn interleave(rom: &[u8]) -> Vec<u8> {
    let half = SMD_BLOCK / 2;
    let blocks = rom.len().div_ceil(SMD_BLOCK);
    let mut out = vec![0u8; SMD_HEADER];
    out[0] = u8::try_from(blocks).unwrap_or(0);
    out[1] = 3;
    out[8] = 0xAA;
    out[9] = 0xBB;
    for chunk in rom.chunks(SMD_BLOCK) {
        let mut b = [0u8; SMD_BLOCK];
        b[..chunk.len()].copy_from_slice(chunk);
        let mut block = [0u8; SMD_BLOCK];
        for i in 0..half {
            block[half + i] = b[2 * i];
            block[i] = b[2 * i + 1];
        }
        out.extend_from_slice(&block);
    }
    out
}
