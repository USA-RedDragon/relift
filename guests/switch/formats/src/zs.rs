//! `.zs` files: zstd frames, most made with a dictionary the game keeps in
//! a pack (Nintendo EPD's games: `Pack/ZsDic.pack.zs`, a SARC holding
//! `zs.zsdic` and others).
//!
//! A file relift writes back is a frame of raw blocks: no compression, no
//! dictionary, so any byte of its content sits at a fixed place in the file
//! ([`raw_offset`]) and a run of bytes can be patched in place. The game's
//! decoder takes such a frame whatever dictionary it would pass.

use crate::error::{Error, Result};

/// The content size of each raw block.
pub const BLOCK: usize = 128 * 1024;
/// The size of a raw frame's header.
pub const HEADER: usize = 10;

/// The content of a zstd frame, decoded with `dictionary` when the frame was made with one.
///
/// # Errors
///
/// The frame is malformed or needs another dictionary.
pub fn decompress(data: &[u8], dictionary: Option<&[u8]>) -> Result<Vec<u8>> {
    use std::io::Read;
    let mut content = Vec::new();
    zstd::stream::Decoder::with_dictionary(data, dictionary.unwrap_or_default())
        .and_then(|mut decoder| decoder.read_to_end(&mut content))
        .map_err(|e| Error::Format(format!("zstd: {e}")))?;
    Ok(content)
}

/// `content` as a frame of raw blocks of [`BLOCK`] bytes: a 4-byte content size, a window of one block.
#[must_use]
pub fn raw_frame(content: &[u8]) -> Vec<u8> {
    let mut out = Vec::with_capacity(HEADER + content.len() + 3 * (content.len() / BLOCK + 1));
    out.extend_from_slice(&0xFD2F_B528u32.to_le_bytes());
    out.push(0x80);
    out.push(7 << 3);
    out.extend_from_slice(&(content.len() as u32).to_le_bytes());
    let mut chunks = content.chunks(BLOCK).peekable();
    if chunks.peek().is_none() {
        out.extend_from_slice(&[1, 0, 0]);
    }
    while let Some(c) = chunks.next() {
        let head = ((c.len() as u32) << 3) | u32::from(chunks.peek().is_none());
        out.extend_from_slice(&head.to_le_bytes()[..3]);
        out.extend_from_slice(c);
    }
    out
}

/// Where byte `at` of the content is in [`raw_frame`]'s output.
#[must_use]
pub fn raw_offset(at: usize) -> usize {
    HEADER + (at / BLOCK + 1) * 3 + at
}

/// The pieces of a run of `bytes` at content offset `at` as they lie in a [`raw_frame`]: split where a block header
/// comes between.
#[must_use]
pub fn raw_runs(at: usize, bytes: &[u8]) -> Vec<(usize, Vec<u8>)> {
    let mut out = Vec::new();
    let mut i = 0;
    while i < bytes.len() {
        let here = at + i;
        let n = (BLOCK - here % BLOCK).min(bytes.len() - i);
        out.push((raw_offset(here), bytes[i..i + n].to_vec()));
        i += n;
    }
    out
}

/// The file `name` of a SARC archive.
///
/// # Errors
///
/// The archive is malformed or has no such file.
pub fn sarc_file<'a>(sarc: &'a [u8], name: &str) -> Result<&'a [u8]> {
    let bad = || Error::Format("sarc: malformed".into());
    let u16le = |o: usize| {
        sarc.get(o..o + 2)
            .map(|b| usize::from(u16::from_le_bytes([b[0], b[1]])))
    };
    let u32le = |o: usize| {
        sarc.get(o..o + 4)
            .map(|b| u32::from_le_bytes([b[0], b[1], b[2], b[3]]) as usize)
    };
    if sarc.get(..4) != Some(b"SARC") {
        return Err(bad());
    }
    let data = u32le(12).ok_or_else(bad)?;
    let head = u16le(4).ok_or_else(bad)?;
    let count = u16le(head + 6).ok_or_else(bad)?;
    let names = head + 12 + 16 * count + 8;
    for i in 0..count {
        let e = head + 12 + 16 * i;
        let attr = u32le(e + 4).ok_or_else(bad)?;
        let (start, end) = (
            u32le(e + 8).ok_or_else(bad)?,
            u32le(e + 12).ok_or_else(bad)?,
        );
        let at = names + (attr & 0xFF_FFFF) * 4;
        let n = sarc.get(at..).ok_or_else(bad)?;
        let len = n.iter().position(|&c| c == 0).ok_or_else(bad)?;
        if &n[..len] == name.as_bytes() {
            return sarc.get(data + start..data + end).ok_or_else(bad);
        }
    }
    Err(Error::Format(format!("sarc: no file {name}")))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_raw_frame_decodes_and_places_each_byte_where_raw_offset_says() {
        let content: Vec<u8> = (0..BLOCK * 2 + 77).map(|i| (i * 7) as u8).collect();
        let frame = raw_frame(&content);
        assert_eq!(decompress(&frame, None).expect("decodes"), content);
        for at in [0, 5, BLOCK - 1, BLOCK, BLOCK * 2 + 76] {
            assert_eq!(frame[raw_offset(at)], content[at]);
        }
        let runs = raw_runs(BLOCK - 1, &[9, 9]);
        assert_eq!(runs.len(), 2);
        assert_eq!(runs[1].0, raw_offset(BLOCK));
    }

    #[test]
    fn large_input_zstd_without_a_declared_size() {
        let mut frame = vec![0x28, 0xb5, 0x2f, 0xfd, 0, 7 << 3];
        for _ in 0..2048 {
            frame.extend_from_slice(&[2, 0, 16, 9]);
        }
        frame.extend_from_slice(&[9, 0, 0, 42]);
        let content = decompress(&frame, None).unwrap();
        assert_eq!(content.len(), (256 << 20) + 1);
        assert_eq!(&content[content.len() - 2..], &[9, 42]);
    }

    #[test]
    fn an_empty_content_is_one_empty_last_block() {
        assert_eq!(
            decompress(&raw_frame(&[]), None).expect("decodes"),
            Vec::<u8>::new()
        );
    }
}
