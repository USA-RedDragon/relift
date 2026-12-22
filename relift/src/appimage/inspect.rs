//! Read only the relift document in a type 2 AppImage. The packager has
//! always used Zstandard SquashFS 4.0. Do not mount or extract the archive,
//! follow its symlinks, or load the runtime or the whole filesystem.

use std::fs::File;
use std::io::{self, Read, Seek, SeekFrom};
use std::ops::Range;

const SUPER: usize = 96;
const META: usize = 8192;
const MAX_DIR: usize = 4 * 1024 * 1024;
const MAX_DOC: u64 = 16 * 1024 * 1024;
const RAW_DATA: u32 = 1 << 24;
const FRAGMENTS_PER_BLOCK: u32 = (META / 16) as u32;

fn bad(what: &str) -> io::Error {
    io::Error::new(io::ErrorKind::InvalidData, what)
}

fn missing() -> io::Error {
    io::Error::new(
        io::ErrorKind::NotFound,
        "no relift self-description in the AppImage",
    )
}

fn le16(b: &[u8], i: usize) -> u16 {
    u16::from_le_bytes(b[i..][..2].try_into().unwrap())
}

fn le32(b: &[u8], i: usize) -> u32 {
    u32::from_le_bytes(b[i..][..4].try_into().unwrap())
}

fn le64(b: &[u8], i: usize) -> u64 {
    u64::from_le_bytes(b[i..][..8].try_into().unwrap())
}

fn take<'a>(b: &mut &'a [u8], n: usize) -> io::Result<&'a [u8]> {
    let (field, rest) = b
        .split_at_checked(n)
        .ok_or_else(|| bad("truncated SquashFS record"))?;
    *b = rest;
    Ok(field)
}

fn at(file: &mut File, offset: u64, buf: &mut [u8]) -> io::Result<()> {
    file.seek(SeekFrom::Start(offset))?;
    file.read_exact(buf)
}

fn elf_end(file: &mut File, len: u64) -> io::Result<u64> {
    let malformed = || bad("invalid type 2 AppImage ELF header or section table");
    let mut h = [0; 64];
    at(file, 0, &mut h)?;
    if !h.starts_with(b"\x7fELF") || h[5] != 1 || h[6] != 1 || &h[8..11] != b"AI\x02" {
        return Err(malformed());
    }
    let (header, shoff, entsize, count, standard) = match h[4] {
        1 => (52, u64::from(le32(&h, 32)), le16(&h, 46), le16(&h, 48), 40),
        2 => (64, le64(&h, 40), le16(&h, 58), le16(&h, 60), 64),
        _ => return Err(malformed()),
    };
    if shoff < header || entsize != standard || count == 0 {
        return Err(malformed());
    }
    let table_end = shoff
        .checked_add(u64::from(entsize) * u64::from(count))
        .filter(|&end| end <= len)
        .ok_or_else(malformed)?;
    let mut last = [0; 64];
    at(
        file,
        table_end - u64::from(entsize),
        &mut last[..usize::from(entsize)],
    )?;
    let (offset, size) = if h[4] == 1 {
        (u64::from(le32(&last, 16)), u64::from(le32(&last, 20)))
    } else {
        (le64(&last, 24), le64(&last, 32))
    };
    offset
        .checked_add(size)
        .map(|end| end.max(table_end))
        .filter(|&end| end <= len)
        .ok_or_else(malformed)
}

struct Squash<'a> {
    file: &'a mut File,
    start: u64,
    used: u64,
    block_size: usize,
    fragments: u32,
    fragment_index: u64,
    inodes: Range<u64>,
    dirs: Range<u64>,
}

impl Squash<'_> {
    fn read(&mut self, offset: u64, bytes: &mut [u8], end: u64) -> io::Result<()> {
        if end > self.used
            || offset
                .checked_add(bytes.len() as u64)
                .is_none_or(|e| e > end)
        {
            return Err(bad("SquashFS record outside its table"));
        }
        at(self.file, self.start + offset, bytes)
    }

    fn block(
        &mut self,
        offset: u64,
        size: usize,
        raw: bool,
        limit: usize,
        end: u64,
    ) -> io::Result<Vec<u8>> {
        if size == 0 || size > limit {
            return Err(bad("invalid SquashFS block length"));
        }
        let mut bytes = vec![0; size];
        self.read(offset, &mut bytes, end)?;
        if raw {
            Ok(bytes)
        } else {
            zstd::bulk::decompress(&bytes, limit)
        }
    }

    fn meta(
        &mut self,
        table: Range<u64>,
        block: u64,
        mut skip: usize,
        len: usize,
    ) -> io::Result<Vec<u8>> {
        let malformed = || bad("invalid SquashFS metadata offset or length");
        let mut offset = table.start.checked_add(block).ok_or_else(malformed)?;
        let mut out = Vec::with_capacity(len);
        while out.len() < len {
            let mut h = [0; 2];
            self.read(offset, &mut h, table.end)?;
            let h = le16(&h, 0);
            let size = usize::from(h & 0x7fff);
            let data = self.block(offset + 2, size, h & 0x8000 != 0, META, table.end)?;
            if skip >= data.len() {
                return Err(malformed());
            }
            let n = (len - out.len()).min(data.len() - skip);
            out.extend_from_slice(&data[skip..skip + n]);
            if out.len() < len && data.len() != META {
                return Err(malformed());
            }
            offset += 2 + size as u64;
            skip = 0;
        }
        Ok(out)
    }

    fn inode(&mut self, reference: u64, len: usize) -> io::Result<Vec<u8>> {
        self.meta(
            self.inodes.clone(),
            reference >> 16,
            (reference & 0xffff) as usize,
            len,
        )
    }

    fn child(&mut self, dir: u64, wanted: &[u8]) -> io::Result<u64> {
        let kind = le16(&self.inode(dir, 2)?, 0);
        let (block, size, skip) = match kind {
            1 => {
                let d = self.inode(dir, 32)?;
                (le32(&d, 16), u32::from(le16(&d, 24)), le16(&d, 26))
            }
            8 => {
                let d = self.inode(dir, 40)?;
                (le32(&d, 24), le32(&d, 20), le16(&d, 34))
            }
            _ => return Err(bad("AppImage metadata path must traverse real directories")),
        };
        let len = size
            .checked_sub(3)
            .and_then(|n| usize::try_from(n).ok())
            .filter(|&n| n <= MAX_DIR)
            .ok_or_else(|| bad("invalid AppImage directory length"))?;
        let data = self.meta(self.dirs.clone(), u64::from(block), usize::from(skip), len)?;
        let mut b = data.as_slice();
        while !b.is_empty() {
            let h = take(&mut b, 12)?;
            let count = le32(h, 0);
            if count >= 256 {
                return Err(bad("invalid SquashFS directory entry count"));
            }
            let inode_block = u64::from(le32(h, 4));
            for _ in 0..=count {
                let entry = take(&mut b, 8)?;
                let n = usize::from(le16(entry, 6)) + 1;
                if n > 256 {
                    return Err(bad("invalid SquashFS directory entry name"));
                }
                if take(&mut b, n)? == wanted {
                    return Ok((inode_block << 16) | u64::from(le16(entry, 0)));
                }
            }
        }
        Err(missing())
    }

    fn data(&mut self, offset: u64, encoded: u32, limit: usize) -> io::Result<Vec<u8>> {
        if offset < SUPER as u64 || encoded >= RAW_DATA * 2 {
            return Err(bad("invalid SquashFS data block"));
        }
        self.block(
            offset,
            (encoded & (RAW_DATA - 1)) as usize,
            encoded & RAW_DATA != 0,
            limit,
            self.inodes.start,
        )
    }

    fn fragment(&mut self, id: u32) -> io::Result<Vec<u8>> {
        if id >= self.fragments {
            return Err(bad("invalid SquashFS fragment index"));
        }
        let at = self
            .fragment_index
            .checked_add(u64::from(id / FRAGMENTS_PER_BLOCK) * 8)
            .ok_or_else(|| bad("invalid SquashFS fragment index offset"))?;
        let mut ptr = [0; 8];
        self.read(at, &mut ptr, self.used)?;
        let start = le64(&ptr, 0);
        if start < self.dirs.end {
            return Err(bad("invalid SquashFS fragment table offset"));
        }
        let entry = self.meta(
            start..self.fragment_index,
            0,
            (id % FRAGMENTS_PER_BLOCK) as usize * 16,
            16,
        )?;
        self.data(le64(&entry, 0), le32(&entry, 8), self.block_size)
    }

    fn first_indexed_block(&mut self, index: u64, end: u64) -> io::Result<u64> {
        let mut pointer = [0; 8];
        self.read(index, &mut pointer, end)?;
        let offset = le64(&pointer, 0);
        if !(self.dirs.start..index).contains(&offset) {
            return Err(bad("invalid SquashFS indexed table offset"));
        }
        Ok(offset)
    }

    fn limit_directory_table(&mut self, successor_index: u64) -> io::Result<()> {
        let successor = self.first_indexed_block(successor_index, self.used)?;
        self.dirs.end = if self.fragments == 0 {
            successor
        } else {
            let slots = u64::from(self.fragments.div_ceil(FRAGMENTS_PER_BLOCK));
            if self
                .fragment_index
                .checked_add(slots * 8)
                .is_none_or(|end| end > successor)
            {
                return Err(bad("invalid SquashFS fragment index length"));
            }
            self.first_indexed_block(self.fragment_index, successor)?
        };
        Ok(())
    }

    fn document(&mut self, reference: u64) -> io::Result<Vec<u8>> {
        let (head, mut offset, len, frag, frag_offset) = match le16(&self.inode(reference, 2)?, 0) {
            2 => {
                let i = self.inode(reference, 32)?;
                (
                    32,
                    u64::from(le32(&i, 16)),
                    u64::from(le32(&i, 28)),
                    le32(&i, 20),
                    le32(&i, 24),
                )
            }
            9 => {
                let i = self.inode(reference, 56)?;
                (56, le64(&i, 16), le64(&i, 24), le32(&i, 44), le32(&i, 48))
            }
            _ => return Err(bad("AppImage metadata must be a regular file")),
        };
        if len > MAX_DOC {
            return Err(bad("AppImage metadata exceeds 16 MiB"));
        }
        let len = len as usize;
        let has_frag = frag != u32::MAX;
        let blocks = if has_frag {
            len / self.block_size
        } else {
            len.div_ceil(self.block_size)
        };
        let inode = self.inode(reference, head + 4 * blocks)?;
        let mut doc = Vec::with_capacity(len);
        for encoded in inode[head..].as_chunks::<4>().0 {
            let n = self.block_size.min(len - doc.len());
            let encoded = le32(encoded, 0);
            if encoded == 0 {
                doc.resize(doc.len() + n, 0);
                continue;
            }
            let data = self.data(offset, encoded, n)?;
            if data.len() != n {
                return Err(bad("wrong SquashFS data block length"));
            }
            offset += u64::from(encoded & (RAW_DATA - 1));
            doc.extend_from_slice(&data);
        }
        if doc.len() != len {
            let data = self.fragment(frag)?;
            let start = frag_offset as usize;
            let end = start
                .checked_add(len - doc.len())
                .ok_or_else(|| bad("invalid SquashFS fragment length"))?;
            doc.extend_from_slice(
                data.get(start..end)
                    .ok_or_else(|| bad("invalid SquashFS fragment length"))?,
            );
        }
        Ok(doc)
    }
}

pub(crate) fn read_info(file: &mut File, len: u64) -> io::Result<Vec<u8>> {
    let start = elf_end(file, len)?;
    let mut s = [0; SUPER];
    at(file, start, &mut s)?;
    if !s.starts_with(b"hsqs") || le16(&s, 28) != 4 || le16(&s, 30) != 0 {
        return Err(bad("AppImage does not contain SquashFS 4.0"));
    }
    if le16(&s, 20) != 6 {
        return Err(bad(
            "AppImage uses unsupported SquashFS compression (expected Zstandard)",
        ));
    }
    let block_size = le32(&s, 12) as usize;
    let used = le64(&s, 40);
    let inodes = le64(&s, 64);
    let dirs = le64(&s, 72);
    let fragments = le32(&s, 16);
    let fragment_index = le64(&s, 80);
    let successor_index = le64(&s, 88).min(le64(&s, 48));
    if !(4096..=1 << 20).contains(&block_size)
        || !block_size.is_power_of_two()
        || !(SUPER as u64 <= inodes
            && inodes < dirs
            && dirs <= successor_index
            && successor_index < used
            && used <= len - start)
    {
        return Err(bad("invalid AppImage SquashFS superblock"));
    }
    let mut fs = Squash {
        file,
        start,
        used,
        block_size,
        fragments,
        fragment_index,
        inodes: inodes..dirs,
        dirs: dirs..used,
    };
    fs.limit_directory_table(successor_index)?;
    let mut inode = le64(&s, 32);
    for part in super::INFO_PATH.split('/') {
        inode = fs.child(inode, part.as_bytes())?;
    }
    fs.document(inode)
}
