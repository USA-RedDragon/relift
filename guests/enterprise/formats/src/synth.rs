//! Synthetic files and disks for tests and tools; never game data.

use crate::exos::HEADER;

/// A module header of `module_type` with `size` and `init` in bytes 2-5.
pub fn header(module_type: u8, size: u16, init: u16) -> Vec<u8> {
    let mut v = vec![0u8; HEADER];
    v[1] = module_type;
    v[2..4].copy_from_slice(&size.to_le_bytes());
    v[4..6].copy_from_slice(&init.to_le_bytes());
    v
}

/// A new application program (type 5) of `len` code bytes.
pub fn app(len: u16) -> Vec<u8> {
    let mut v = header(5, len, 0);
    v.extend((0..len).map(|i| (i % 251) as u8));
    v
}

/// A bit writer for the relocatable stream.
#[derive(Default)]
pub struct Stream {
    bytes: Vec<u8>,
    bits: usize,
}

impl Stream {
    fn bit(&mut self, b: bool) {
        if self.bits.is_multiple_of(8) {
            self.bytes.push(0);
        }
        if b {
            *self.bytes.last_mut().expect("a byte") |= 0x80 >> (self.bits % 8);
        }
        self.bits += 1;
    }

    fn put(&mut self, v: u32, n: usize) {
        for i in (0..n).rev() {
            self.bit(v >> i & 1 != 0);
        }
    }

    fn word(&mut self, w: u16) {
        self.put(u32::from(w.swap_bytes()), 16);
    }

    /// An absolute byte.
    pub fn byte(mut self, v: u8) -> Self {
        self.put(0, 1);
        self.put(u32::from(v), 8);
        self
    }

    /// A relocatable word.
    pub fn reloc(mut self, w: u16) -> Self {
        self.put(0b100, 3);
        self.word(w);
        self
    }

    /// Set the run time page.
    pub fn page(mut self, p: u8) -> Self {
        self.put(0b10100, 5);
        self.put(u32::from(p), 2);
        self
    }

    /// Restore the run time page.
    pub fn restore(mut self) -> Self {
        self.put(0b10101, 5);
        self
    }

    /// Add `off` to the location counter.
    pub fn skip(mut self, off: u16) -> Self {
        self.put(0b1011, 4);
        self.word(off);
        self
    }

    /// End the module and return the bytes.
    pub fn end(mut self) -> Vec<u8> {
        self.put(0b110, 3);
        self.bytes
    }
}

/// A FAT12 720 KB volume (with a boot sector when `bpb`) holding `files`
/// in its root directory, each in consecutive clusters from 2.
pub fn fat_720k(bpb: bool, label: Option<&str>, files: &[(&str, &[u8])]) -> Vec<u8> {
    let mut v = vec![0u8; 737_280];
    if bpb {
        v[0..3].copy_from_slice(&[0xeb, 0x3c, 0x90]);
        v[3..11].copy_from_slice(b"RELIFT  ");
        v[11..13].copy_from_slice(&512u16.to_le_bytes());
        v[13] = 2;
        v[14..16].copy_from_slice(&1u16.to_le_bytes());
        v[16] = 2;
        v[17..19].copy_from_slice(&112u16.to_le_bytes());
        v[19..21].copy_from_slice(&1440u16.to_le_bytes());
        v[21] = 0xf9;
        v[22..24].copy_from_slice(&3u16.to_le_bytes());
        v[24..26].copy_from_slice(&9u16.to_le_bytes());
        v[26..28].copy_from_slice(&2u16.to_le_bytes());
        v[510] = 0x55;
        v[511] = 0xaa;
    }
    let fat = 512;
    let set = |v: &mut Vec<u8>, c: usize, val: u16| {
        for copy in 0..2 {
            let at = fat + copy * 3 * 512 + c * 3 / 2;
            let w = u16::from_le_bytes([v[at], v[at + 1]]);
            let w = if c & 1 == 0 {
                w & 0xf000 | val
            } else {
                w & 0x000f | val << 4
            };
            v[at..at + 2].copy_from_slice(&w.to_le_bytes());
        }
    };
    set(&mut v, 0, 0xff9);
    set(&mut v, 1, 0xfff);
    let root = (1 + 2 * 3) * 512;
    let data = root + 112 * 32;
    let mut slot = 0;
    if let Some(l) = label {
        let mut n = [b' '; 11];
        n[..l.len()].copy_from_slice(l.as_bytes());
        v[root..root + 11].copy_from_slice(&n);
        v[root + 11] = 0x08;
        slot = 1;
    }
    let mut cluster = 2usize;
    for (name, body) in files {
        let e = root + slot * 32;
        slot += 1;
        let (base, ext) = name.split_once('.').unwrap_or((name, ""));
        let mut n = [b' '; 11];
        n[..base.len()].copy_from_slice(base.as_bytes());
        n[8..8 + ext.len()].copy_from_slice(ext.as_bytes());
        v[e..e + 11].copy_from_slice(&n);
        v[e + 11] = 0x20;
        v[e + 26..e + 28].copy_from_slice(&(cluster as u16).to_le_bytes());
        v[e + 28..e + 32].copy_from_slice(&(body.len() as u32).to_le_bytes());
        let count = body.len().div_ceil(1024).max(1);
        for (i, chunk) in body.chunks(1024).enumerate() {
            let at = data + (cluster + i - 2) * 1024;
            v[at..at + chunk.len()].copy_from_slice(chunk);
        }
        for i in 0..count {
            let next = if i + 1 == count {
                0xfff
            } else {
                (cluster + i + 1) as u16
            };
            set(&mut v, cluster + i, next);
        }
        cluster += count;
    }
    v
}
