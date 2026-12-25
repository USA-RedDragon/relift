//! Synthetic images for tests and tools; never anyone's program or disk.

use crate::atr::{BootLayout, Disk};
use crate::atx::{Atx, Header, Sector, Track};
use crate::cas::{Cas, Chunk, Control, record};
use crate::dos2::{DIR_FIRST, Link, VTOC, VTOC2};

/// `len` bytes of a position-dependent pattern.
#[must_use]
pub fn pattern(len: usize, seed: u8) -> Vec<u8> {
    (0..len)
        .map(|i| (i as u8).wrapping_mul(7).wrapping_add(seed) ^ (i >> 8) as u8)
        .collect()
}

/// A binary load file from (start, data, `$FFFF` before it) segments.
#[must_use]
pub fn xex(segments: &[(u16, &[u8], bool)]) -> Vec<u8> {
    let mut out = Vec::new();
    for (start, data, marker) in segments {
        if *marker {
            out.extend_from_slice(&[0xFF, 0xFF]);
        }
        out.extend_from_slice(&start.to_le_bytes());
        out.extend_from_slice(&(start + data.len() as u16 - 1).to_le_bytes());
        out.extend_from_slice(data);
    }
    out
}

/// A boot sector header: flags, sector count, load and init addresses.
#[must_use]
pub fn boot_header(sectors: u8, load: u16, init: u16) -> [u8; 6] {
    let l = load.to_le_bytes();
    let i = init.to_le_bytes();
    [0, sectors, l[0], l[1], i[0], i[1]]
}

fn next_free(used: &[bool], from: u32) -> u32 {
    let mut n = from;
    while used[n as usize] || (VTOC..DIR_FIRST + 8).contains(&n) || n == VTOC2 {
        n += 1;
    }
    n
}

/// A DOS 2 disk of `count` sectors of `size` bytes (720 x 128, 1040 x 128
/// or 720 x 256) holding `files` (`NAME.EXT`, bytes), with a boot header in
/// sector 1, the VTOC, the directory and the file chains.
#[must_use]
pub fn dos2_disk(size: u16, count: u32, files: &[(&str, &[u8])]) -> Disk {
    let layout = if size == 256 {
        BootLayout::Packed
    } else {
        BootLayout::Uniform
    };
    let mut d = Disk::blank(size, count, layout);
    d.write_sector(1, &boot_header(3, 0x0700, 0x1540))
        .expect("sector 1 exists");
    let mut used = vec![false; count as usize + 1];
    used[0] = true;
    for u in used.iter_mut().take(4) {
        *u = true;
    }
    let room = usize::from(size) - 3;
    let mut dir = vec![0u8; 8 * 128];
    let mut at = 4;
    for (i, (name, data)) in files.iter().enumerate() {
        let parts: Vec<&str> = name.splitn(2, '.').collect();
        let pieces: Vec<&[u8]> = if data.is_empty() {
            vec![&[][..]]
        } else {
            data.chunks(room).collect()
        };
        let mut chain = Vec::new();
        for _ in &pieces {
            at = next_free(&used, at);
            used[at as usize] = true;
            chain.push(at);
        }
        for (k, piece) in pieces.iter().enumerate() {
            let next = chain.get(k + 1).copied().unwrap_or(0);
            let mut s = vec![0u8; d.sector_len(chain[k])];
            s[..piece.len()].copy_from_slice(piece);
            let link = Link {
                file: i as u8,
                next: next as u16,
                used: piece.len(),
            };
            let n = s.len();
            s[n - 3..].copy_from_slice(&link.encode());
            d.write_sector(chain[k], &s).expect("file sector exists");
        }
        let e = &mut dir[i * 16..i * 16 + 16];
        e[0] = 0x42;
        e[1..3].copy_from_slice(&(chain.len() as u16).to_le_bytes());
        e[3..5].copy_from_slice(&(chain[0] as u16).to_le_bytes());
        let mut nm = [b' '; 11];
        nm[..parts[0].len()].copy_from_slice(parts[0].as_bytes());
        if let Some(x) = parts.get(1) {
            nm[8..8 + x.len()].copy_from_slice(x.as_bytes());
        }
        e[5..16].copy_from_slice(&nm);
    }
    for s in 0..8u32 {
        let chunk = &dir[s as usize * 128..s as usize * 128 + 128];
        d.write_sector(DIR_FIRST + s, chunk)
            .expect("directory sector exists");
    }
    for n in VTOC..DIR_FIRST + 8 {
        used[n as usize] = true;
    }
    if count >= VTOC2 {
        used[VTOC2 as usize] = true;
    }
    let mut v = vec![0u8; 128];
    v[0] = 2;
    let total: u16 = if count == 1040 { 1010 } else { 707 };
    let low_top = 719.min(count);
    let free_low = (1..=low_top).filter(|n| !used[*n as usize]).count() as u16;
    v[1..3].copy_from_slice(&total.to_le_bytes());
    v[3..5].copy_from_slice(&free_low.to_le_bytes());
    for n in 0..720u32 {
        if n <= low_top && !used.get(n as usize).copied().unwrap_or(true) {
            v[10 + (n / 8) as usize] |= 0x80 >> (n % 8);
        }
    }
    d.write_sector(VTOC, &v).expect("VTOC exists");
    if count == 1040 {
        let mut v2 = vec![0u8; 128];
        let mut free_high = 0u16;
        for n in 48..1024u32 {
            if !used[n as usize] {
                v2[((n - 48) / 8) as usize] |= 0x80 >> (n % 8);
                if n >= 720 {
                    free_high += 1;
                }
            }
        }
        v2[122..124].copy_from_slice(&free_high.to_le_bytes());
        d.write_sector(VTOC2, &v2).expect("VTOC2 exists");
    }
    d
}

/// A tape holding `data` as a boot file loaded at `load` with init `init`:
/// a FUJI chunk, a baud chunk, the records and the end-of-file record.
#[must_use]
pub fn boot_tape(description: &str, load: u16, init: u16, data: &[u8]) -> Cas {
    let mut body = boot_header(0, load, init).to_vec();
    body.extend_from_slice(data);
    let records = body.len().div_ceil(128);
    body[1] = records as u8;
    body.resize(records * 128, 0);
    let mut chunks = vec![
        Chunk {
            tag: *b"FUJI",
            aux: 0,
            data: description.as_bytes().to_vec(),
            offset: 0,
        },
        Chunk {
            tag: *b"baud",
            aux: 600,
            data: Vec::new(),
            offset: 0,
        },
    ];
    for (i, r) in body.chunks(128).enumerate() {
        chunks.push(Chunk {
            tag: *b"data",
            aux: if i == 0 { 20000 } else { 250 },
            data: record(Control::Full, r),
            offset: 0,
        });
    }
    chunks.push(Chunk {
        tag: *b"data",
        aux: 250,
        data: record(Control::End, &[]),
        offset: 0,
    });
    let bytes = Cas { chunks }.encode();
    Cas::parse(&bytes).expect("a synthetic tape reads back")
}

/// A single-density ATX with `tracks` tracks of 18 sectors, each sector
/// filled with its logical number; `extra` sectors (track, sector) are
/// added again with the CRC bit set, as duplicates.
#[must_use]
pub fn atx(tracks: u8, extra: &[(u8, u8)]) -> Atx {
    let mut out = Vec::new();
    for t in 0..tracks {
        let mut sectors: Vec<Sector> = (1..=18u8)
            .map(|s| Sector {
                number: s,
                status: 0,
                position: u16::from(s - 1) * 1400,
                data: Some(vec![(u32::from(t) * 18 + u32::from(s)) as u8; 128]),
                weak_offset: None,
                size_code: None,
            })
            .collect();
        for (et, es) in extra {
            if *et == t {
                sectors.push(Sector {
                    number: *es,
                    status: 0x08,
                    position: 25_500,
                    data: Some(vec![0xEE; 128]),
                    weak_offset: None,
                    size_code: None,
                });
            }
        }
        out.push(Track {
            number: t,
            side: 0,
            sector_count: sectors.len() as u16,
            rate: 0,
            flags: 0,
            sectors,
            unknown_chunks: Vec::new(),
        });
    }
    Atx {
        header: Header {
            version: 1,
            min_version: 1,
            creator: 0x0003,
            creator_version: 0,
            flags: 0,
            image_type: 0,
            density: 0,
            image_id: 0,
            image_version: 0,
            start: 48,
            end: 0,
        },
        tracks: out,
        other_records: Vec::new(),
    }
}
