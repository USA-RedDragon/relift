//! Synthetic images of every supported format, built from the layouts alone.
//! The sector data is a deterministic pattern; no retail data is involved.

/// Returns `len` bytes of a deterministic pattern chosen by `seed`.
#[must_use]
pub fn pattern(len: usize, seed: u8) -> Vec<u8> {
    (0..len)
        .map(|i| {
            (i as u32)
                .wrapping_mul(131)
                .wrapping_add(u32::from(seed) * 17) as u8
                ^ (i >> 8) as u8
        })
        .collect()
}

/// One sector of a synthetic D88 or NFD track.
#[derive(Debug, Clone)]
pub struct SynthSector {
    /// Cylinder ID.
    pub c: u8,
    /// Head ID.
    pub h: u8,
    /// Record ID.
    pub r: u8,
    /// Size code.
    pub n: u8,
    /// Recorded in FM.
    pub fm: bool,
    /// Deleted data mark.
    pub deleted: u8,
    /// Status byte.
    pub status: u8,
    /// Sector data.
    pub data: Vec<u8>,
}

impl SynthSector {
    /// A plain MFM sector holding the pattern of `seed`.
    #[must_use]
    pub fn new(c: u8, h: u8, r: u8, n: u8, seed: u8) -> Self {
        Self {
            c,
            h,
            r,
            n,
            fm: false,
            deleted: 0,
            status: 0,
            data: pattern(128usize << n, seed),
        }
    }
}

/// Builds a D88 image from `tracks`, given as track index and sectors.
#[must_use]
pub fn d88(
    name: &str,
    media_byte: u8,
    protect: bool,
    tracks: &[(usize, Vec<SynthSector>)],
) -> Vec<u8> {
    let mut blobs = Vec::new();
    for (index, sectors) in tracks {
        let mut blob = Vec::new();
        for sector in sectors {
            blob.extend_from_slice(&[sector.c, sector.h, sector.r, sector.n]);
            blob.extend_from_slice(&(sectors.len() as u16).to_le_bytes());
            blob.push(if sector.fm { 0x40 } else { 0x00 });
            blob.push(sector.deleted);
            blob.push(sector.status);
            blob.extend_from_slice(&[0; 5]);
            blob.extend_from_slice(&(sector.data.len() as u16).to_le_bytes());
            blob.extend_from_slice(&sector.data);
        }
        blobs.push((*index, blob));
    }
    let mut out = vec![0u8; 0x2B0];
    let bytes = name.as_bytes();
    let take = bytes.len().min(16);
    out[..take].copy_from_slice(&bytes[..take]);
    out[0x1A] = if protect { 0x10 } else { 0 };
    out[0x1B] = media_byte;
    let mut offset = 0x2B0u32;
    for (index, blob) in &blobs {
        out[0x20 + index * 4..0x24 + index * 4].copy_from_slice(&offset.to_le_bytes());
        offset += blob.len() as u32;
    }
    out[0x1C..0x20].copy_from_slice(&offset.to_le_bytes());
    for (_, blob) in &blobs {
        out.extend_from_slice(blob);
    }
    out
}

/// A small 2D D88 disk: a name, 4 tracks of 4 sectors of 256 bytes, one FM
/// sector, one deleted sector and one sector with a data CRC status.
#[must_use]
pub fn d88_small() -> Vec<u8> {
    let tracks: Vec<(usize, Vec<SynthSector>)> = (0..4)
        .map(|t| {
            let mut sectors: Vec<SynthSector> = (1..=4)
                .map(|r| SynthSector::new((t / 2) as u8, (t % 2) as u8, r, 1, (t * 8) as u8 + r))
                .collect();
            if t == 1 {
                sectors[0].fm = true;
                sectors[1].deleted = 0x10;
                sectors[1].status = 0x10;
                sectors[2].status = 0xB0;
            }
            (t, sectors)
        })
        .collect();
    d88("SYNTH DISK", 0x00, false, &tracks)
}

/// A D88 2HD disk with the given media byte and write protect flag, one
/// track of 8 sectors of 1024 bytes.
#[must_use]
pub fn d88_media(media_byte: u8, protect: bool) -> Vec<u8> {
    let sectors = (1..=8).map(|r| SynthSector::new(0, 0, r, 3, r)).collect();
    d88("MEDIA", media_byte, protect, &[(0, sectors)])
}

/// Two D88 disks, concatenated.
#[must_use]
pub fn d88_multi() -> Vec<u8> {
    let mut out = d88_small();
    out.extend_from_slice(&d88_media(0x20, true));
    out
}

/// The raw 2HD HDM image: 77 x 2 x 8 sectors of 1024 bytes.
#[must_use]
pub fn hdm() -> Vec<u8> {
    pattern(1_261_568, 3)
}

/// The raw 2D image: 40 x 2 x 16 sectors of 256 bytes.
#[must_use]
pub fn two_d() -> Vec<u8> {
    pattern(327_680, 5)
}

/// A raw IMG image of `len` bytes.
#[must_use]
pub fn img(len: usize) -> Vec<u8> {
    pattern(len, 7)
}

/// The raw IMG sizes: 320K, 360K, 640K, 720K, 1.2M, 1.23M and 1.44M.
pub const IMG_SIZES: [usize; 7] = [
    327_680, 368_640, 655_360, 737_280, 1_228_800, 1_261_568, 1_474_560,
];

/// An FDI image of `cylinders` x 2 x `sectors` sectors of `sector_size`
/// bytes with a 4096-byte header and the given media code.
#[must_use]
pub fn fdi(media_code: u32, cylinders: u32, sectors: u32, sector_size: u32) -> Vec<u8> {
    let mut header = vec![0u8; 4096];
    let fields = [
        0,
        media_code,
        4096,
        sector_size * sectors * 2 * cylinders,
        sector_size,
        sectors,
        2,
        cylinders,
    ];
    for (i, value) in fields.iter().enumerate() {
        header[i * 4..i * 4 + 4].copy_from_slice(&value.to_le_bytes());
    }
    let mut out = header;
    out.extend_from_slice(&pattern(
        (sector_size * sectors * 2 * cylinders) as usize,
        9,
    ));
    out
}

/// A 2HD FDI image.
#[must_use]
pub fn fdi_2hd() -> Vec<u8> {
    fdi(0x90, 77, 8, 1024)
}

/// A DIM image of media byte `media` (0 = 2HD) with the tracks in `saved`
/// stored.
#[must_use]
pub fn dim(media: u8, saved: &[usize]) -> Vec<u8> {
    let (track_bytes, tracks) = match media {
        0 => (8 * 1024, 154),
        1 | 3 => (9 * 1024, 160),
        2 => (15 * 512, 160),
        _ => (18 * 512, 160),
    };
    let mut out = vec![0u8; 256];
    out[0] = media;
    for &track in saved {
        if track < tracks {
            out[1 + track] = 1;
        }
    }
    out[0xAB..0xAB + 11].copy_from_slice(b"DIFC HEADER");
    for (i, _) in saved.iter().enumerate() {
        out.extend_from_slice(&pattern(track_bytes, 20 + i as u8));
    }
    out
}

fn nfd_header(magic: &[u8; 15], head_size: u32, protect: bool) -> Vec<u8> {
    let mut out = vec![0u8; 0x120];
    out[..15].copy_from_slice(magic);
    out[0x10..0x1D].copy_from_slice(b"synth comment");
    out[0x110..0x114].copy_from_slice(&head_size.to_le_bytes());
    out[0x114] = u8::from(protect);
    out[0x115] = 2;
    out
}

/// An NFD r0 image: 2 tracks of 8 sectors of 512 bytes (PDA 10h), one FM
/// sector and one deleted sector.
#[must_use]
pub fn nfd_r0() -> Vec<u8> {
    let head_size = 0x120 + 163 * 26 * 16;
    let mut out = nfd_header(b"T98FDDIMAGE.R0\0", head_size as u32, false);
    let mut map = vec![0u8; 163 * 26 * 16];
    for entry in map.chunks_mut(16) {
        entry[..11].fill(0xFF);
    }
    let mut data = Vec::new();
    for track in 0..2usize {
        for slot in 0..8usize {
            let e = &mut map[(track * 26 + slot) * 16..][..16];
            e.fill(0);
            e[0] = (track / 2) as u8;
            e[1] = (track % 2) as u8;
            e[2] = slot as u8 + 1;
            e[3] = 2;
            e[4] = u8::from(!(track == 1 && slot == 0));
            e[5] = u8::from(track == 1 && slot == 1);
            e[10] = 0x10;
            data.extend_from_slice(&pattern(512, (track * 8 + slot) as u8));
        }
    }
    out.extend_from_slice(&map);
    out.extend_from_slice(&data);
    out
}

/// An NFD r1 image: 2 tracks of 4 sectors of 256 bytes (PDA 90h); the
/// first sector of track 0 has two retry copies and track 1 has one special
/// read entry.
#[must_use]
pub fn nfd_r1() -> Vec<u8> {
    let table = 164 * 4;
    let track0_meta = 0x120 + table;
    let track0_len = 16 + 4 * 16;
    let track1_meta = track0_meta + track0_len;
    let track1_len = 16 + 4 * 16 + 16;
    let head_size = track1_meta + track1_len;
    let mut out = nfd_header(b"T98FDDIMAGE.R1\0", head_size as u32, true);
    let mut offsets = vec![0u8; table];
    offsets[0..4].copy_from_slice(&(track0_meta as u32).to_le_bytes());
    offsets[4..8].copy_from_slice(&(track1_meta as u32).to_le_bytes());
    out.extend_from_slice(&offsets);
    let mut payload = Vec::new();
    for track in 0..2usize {
        let mut meta = vec![0u8; 16];
        meta[0..2].copy_from_slice(&4u16.to_le_bytes());
        meta[2..4].copy_from_slice(&(track as u16).to_le_bytes());
        for slot in 0..4usize {
            let mut e = [0u8; 16];
            e[0] = 0;
            e[1] = track as u8;
            e[2] = slot as u8 + 1;
            e[3] = 1;
            e[4] = 1;
            e[10] = if track == 0 && slot == 0 { 2 } else { 0 };
            e[11] = 0x90;
            meta.extend_from_slice(&e);
            let copies = 1 + usize::from(e[10]);
            for copy in 0..copies {
                payload.extend_from_slice(&pattern(256, (track * 4 + slot + copy * 50) as u8));
            }
        }
        if track == 1 {
            let mut e = [0u8; 16];
            e[0] = 6;
            e[1] = 0;
            e[2] = 1;
            e[3] = 9;
            e[4] = 1;
            e[10..14].copy_from_slice(&256u32.to_le_bytes());
            meta.extend_from_slice(&e);
            payload.extend_from_slice(&pattern(256, 99));
        }
        out.extend_from_slice(&meta);
    }
    out.extend_from_slice(&payload);
    out
}

/// An HDI image of the given geometry with a 4096-byte header.
#[must_use]
pub fn hdi(cylinders: u32, heads: u32, sectors: u32, sector_size: u32) -> Vec<u8> {
    let total = cylinders * heads * sectors;
    let mut header = vec![0u8; 4096];
    let fields = [0, 0, 4096, total, sector_size, sectors, heads, cylinders];
    for (i, value) in fields.iter().enumerate().skip(2) {
        header[i * 4..i * 4 + 4].copy_from_slice(&value.to_le_bytes());
    }
    header[8..12].copy_from_slice(&4096u32.to_le_bytes());
    let mut out = header;
    out.extend_from_slice(&pattern((total * sector_size) as usize, 11));
    out
}

/// An NHD image of the given geometry.
#[must_use]
pub fn nhd(cylinders: u32, heads: u16, sectors: u16, sector_size: u16) -> Vec<u8> {
    let mut header = vec![0u8; 512];
    header[..15].copy_from_slice(b"T98HDDIMAGE.R0\0");
    header[0x110..0x114].copy_from_slice(&512u32.to_le_bytes());
    header[0x114..0x118].copy_from_slice(&cylinders.to_le_bytes());
    header[0x118..0x11A].copy_from_slice(&heads.to_le_bytes());
    header[0x11A..0x11C].copy_from_slice(&sectors.to_le_bytes());
    header[0x11C..0x11E].copy_from_slice(&sector_size.to_le_bytes());
    let total = cylinders as usize * heads as usize * sectors as usize * sector_size as usize;
    let mut out = header;
    out.extend_from_slice(&pattern(total, 13));
    out
}

/// A THD image of `cylinders` cylinders of 8 heads, 33 sectors, 256 bytes.
#[must_use]
pub fn thd(cylinders: u16) -> Vec<u8> {
    let mut header = vec![0u8; 256];
    header[..2].copy_from_slice(&cylinders.to_le_bytes());
    let mut out = header;
    out.extend_from_slice(&pattern(cylinders as usize * 8 * 33 * 256, 15));
    out
}

/// A raw flat hard disk of `cylinders` cylinders of 128 KiB.
#[must_use]
pub fn raw_flat(cylinders: usize) -> Vec<u8> {
    pattern(cylinders * 8 * 32 * 512, 17)
}

/// A raw flat AT hard disk of `cylinders` cylinders of 504 KiB.
#[must_use]
pub fn at_flat(cylinders: usize) -> Vec<u8> {
    pattern(cylinders * 16 * 63 * 512, 19)
}

/// One sector of a synthetic DSK track: the ID field, ST1, ST2 and the
/// stored bytes.
#[derive(Debug, Clone)]
pub struct DskSector {
    /// C, H, R, N.
    pub chrn: [u8; 4],
    /// FDC status 1.
    pub st1: u8,
    /// FDC status 2.
    pub st2: u8,
    /// Stored bytes.
    pub data: Vec<u8>,
}

impl DskSector {
    /// A sector of the nominal size of `n` holding the pattern of `seed`.
    #[must_use]
    pub fn new(c: u8, h: u8, r: u8, n: u8, seed: u8) -> Self {
        Self {
            chrn: [c, h, r, n],
            st1: 0,
            st2: 0,
            data: pattern(128usize << n, seed),
        }
    }
}

fn dsk_track(cyl: u8, side: u8, size_code: u8, sectors: &[DskSector], extended: bool) -> Vec<u8> {
    let mut tib = [0u8; 256];
    tib[..12].copy_from_slice(b"Track-Info\r\n");
    tib[0x10] = cyl;
    tib[0x11] = side;
    tib[0x12] = 1;
    tib[0x13] = 2;
    tib[0x14] = size_code;
    tib[0x15] = sectors.len() as u8;
    tib[0x16] = 0x52;
    tib[0x17] = 0xE5;
    for (i, s) in sectors.iter().enumerate() {
        let e = &mut tib[0x18 + i * 8..0x20 + i * 8];
        e[..4].copy_from_slice(&s.chrn);
        e[4] = s.st1;
        e[5] = s.st2;
        if extended {
            e[6..8].copy_from_slice(&(s.data.len() as u16).to_le_bytes());
        }
    }
    let mut out = tib.to_vec();
    for s in sectors {
        out.extend_from_slice(&s.data);
    }
    out.resize(out.len().div_ceil(256) * 256, 0);
    out
}

/// A standard CPCEMU DSK image: `tracks` tracks of one side, each with nine
/// 512-byte sectors numbered from `first_id` (0xC1 data, 0x41 system, 0x01
/// +3).
#[must_use]
pub fn dsk(tracks: u8, first_id: u8) -> Vec<u8> {
    let mut header = [0u8; 256];
    header[..34].copy_from_slice(b"MV - CPCEMU Disk-File\r\nDisk-Info\r\n");
    header[0x22..0x2E].copy_from_slice(b"relift synth");
    header[0x30] = tracks;
    header[0x31] = 1;
    let blocks: Vec<Vec<u8>> = (0..tracks)
        .map(|t| {
            let sectors: Vec<DskSector> = (0..9)
                .map(|i| DskSector::new(t, 0, first_id + i, 2, t.wrapping_mul(9).wrapping_add(i)))
                .collect();
            dsk_track(t, 0, 2, &sectors, false)
        })
        .collect();
    header[0x32..0x34].copy_from_slice(&(blocks[0].len() as u16).to_le_bytes());
    let mut out = header.to_vec();
    for b in blocks {
        out.extend_from_slice(&b);
    }
    out
}

/// An Extended DSK image of `sides` sides from slots given in file order;
/// `None` is an unformatted slot (track size 0) and an empty list a
/// formatted blank track.
#[must_use]
pub fn edsk(sides: u8, slots: &[Option<Vec<DskSector>>]) -> Vec<u8> {
    let mut header = [0u8; 256];
    header[..34].copy_from_slice(b"EXTENDED CPC DSK File\r\nDisk-Info\r\n");
    header[0x22..0x2E].copy_from_slice(b"relift synth");
    header[0x30] = (slots.len() / usize::from(sides)) as u8;
    header[0x31] = sides;
    let mut body = Vec::new();
    for (i, slot) in slots.iter().enumerate() {
        if let Some(sectors) = slot {
            let cyl = (i / usize::from(sides)) as u8;
            let side = (i % usize::from(sides)) as u8;
            let n = sectors.first().map_or(2, |s| s.chrn[3]);
            let block = dsk_track(cyl, side, n, sectors, true);
            header[0x34 + i] = (block.len() / 256) as u8;
            body.extend_from_slice(&block);
        }
    }
    let mut out = header.to_vec();
    out.extend_from_slice(&body);
    out
}

/// An Extended DSK image that uses what copy protections rely on: a track
/// with a repeated ID, an ID of another track, a weak sector stored as three
/// copies, a data CRC error, a deleted sector, a sector whose stored length
/// differs from N, a formatted blank track and an unformatted slot.
#[must_use]
pub fn edsk_protected() -> Vec<u8> {
    let plain: Vec<DskSector> = (0..9)
        .map(|i| DskSector::new(0, 0, 0xC1 + i, 2, i))
        .collect();
    let mut weak = DskSector::new(1, 0, 0xC2, 2, 40);
    weak.st1 = 0x20;
    weak.st2 = 0x20;
    weak.data = [pattern(512, 41), pattern(512, 42), pattern(512, 43)].concat();
    let mut deleted = DskSector::new(1, 0, 0xC3, 2, 44);
    deleted.st2 = 0x40;
    let mut short = DskSector::new(1, 0, 0xC4, 6, 45);
    short.data = pattern(6144, 45);
    let odd = vec![
        DskSector::new(1, 0, 0xC1, 2, 30),
        DskSector::new(1, 0, 0xC1, 2, 31),
        DskSector::new(39, 1, 0xC5, 2, 32),
        weak,
        deleted,
        short,
    ];
    edsk(1, &[Some(plain), Some(odd), Some(Vec::new()), None])
}

/// A `.st` image of `cylinders` x `heads` x `sectors` 512-byte sectors whose
/// boot sector's parameter block gives that layout.
#[must_use]
pub fn st(cylinders: u8, heads: u8, sectors: u8) -> Vec<u8> {
    let total = usize::from(cylinders) * usize::from(heads) * usize::from(sectors);
    let mut out = pattern(total * 512, 0x57);
    let boot = &mut out[..512];
    boot[0] = 0x60;
    boot[1] = 0x38;
    boot[11..13].copy_from_slice(&512u16.to_le_bytes());
    boot[13] = 2;
    boot[14..16].copy_from_slice(&1u16.to_le_bytes());
    boot[16] = 2;
    boot[17..19].copy_from_slice(&112u16.to_le_bytes());
    boot[19..21].copy_from_slice(&(total as u16).to_le_bytes());
    boot[21] = 0xF9;
    boot[22..24].copy_from_slice(&5u16.to_le_bytes());
    boot[24..26].copy_from_slice(&u16::from(sectors).to_le_bytes());
    boot[26..28].copy_from_slice(&u16::from(heads).to_le_bytes());
    out
}

/// An `.msa` image of `st` bytes laid out as `heads` x `sectors` from
/// cylinder `first` to `last`, with every other track stored packed (runs of
/// filler) and the rest stored as they are.
#[must_use]
pub fn msa(heads: u16, sectors: u16, first: u16, last: u16) -> Vec<u8> {
    let mut out = Vec::new();
    for w in [0x0E0Fu16, sectors, heads - 1, first, last] {
        out.extend_from_slice(&w.to_be_bytes());
    }
    let track = usize::from(sectors) * 512;
    let mut n = 0u8;
    for _ in first..=last {
        for _ in 0..heads {
            let body = if n.is_multiple_of(2) {
                let mut b = vec![0xE5, 0xE5, 0x00, 0x01, 0xE5, 0x00];
                b.extend_from_slice(&((track - 2) as u16).to_be_bytes());
                b.push(0x12);
                b
            } else {
                pattern(track, n)
            };
            out.extend_from_slice(&(body.len() as u16).to_be_bytes());
            out.extend_from_slice(&body);
            n = n.wrapping_add(1);
        }
    }
    out
}

/// One sector of a synthetic `.stx` track.
#[derive(Debug, Clone)]
pub struct StxSynthSector {
    /// The ID bytes C, H, R, N.
    pub chrn: [u8; 4],
    /// The WD1772 status byte as Pasti stores it.
    pub status: u8,
    /// The ID position in bits from the index.
    pub position: u16,
    /// The read time in 1/16384 of nominal.
    pub read_time: u16,
    /// The data (empty for record not found).
    pub data: Vec<u8>,
    /// The fuzzy mask.
    pub fuzzy: Option<Vec<u8>>,
}

/// One track record of a synthetic `.stx` image.
#[derive(Debug, Clone)]
pub struct StxSynthTrack {
    /// Cylinder.
    pub cylinder: u8,
    /// Head.
    pub head: u8,
    /// Sectors with descriptors; `None` for a plain track of `plain` sectors.
    pub sectors: Option<Vec<StxSynthSector>>,
    /// The sectors of a plain track.
    pub plain: Vec<Vec<u8>>,
    /// A raw Read Track image and an optional sync offset.
    pub raw: Option<(Vec<u8>, Option<u16>)>,
    /// Bytes after the sector data: a revision 2 timing record.
    pub tail: Vec<u8>,
}

/// An `.stx` image of `tracks`.
#[must_use]
pub fn stx(tracks: &[StxSynthTrack]) -> Vec<u8> {
    let mut out = Vec::new();
    out.extend_from_slice(b"RSY\0");
    out.extend_from_slice(&3u16.to_le_bytes());
    out.extend_from_slice(&1u16.to_le_bytes());
    out.extend_from_slice(&[0, 0]);
    out.push(tracks.len() as u8);
    out.push(2);
    out.extend_from_slice(&[0; 4]);
    for t in tracks {
        let mut descriptors = Vec::new();
        let mut fuzzy = Vec::new();
        let mut area = Vec::new();
        let mut flags = 0u16;
        let count;
        if let Some(sectors) = &t.sectors {
            flags |= 0x0001;
            count = sectors.len();
            if let Some((bytes, sync)) = &t.raw {
                flags |= 0x0040;
                if let Some(s) = sync {
                    flags |= 0x0080;
                    area.extend_from_slice(&s.to_le_bytes());
                }
                area.extend_from_slice(&(bytes.len() as u16).to_le_bytes());
                area.extend_from_slice(bytes);
            }
            for s in sectors {
                let off = area.len() as u32;
                area.extend_from_slice(&s.data);
                if let Some(m) = &s.fuzzy {
                    fuzzy.extend_from_slice(m);
                }
                descriptors.extend_from_slice(&off.to_le_bytes());
                descriptors.extend_from_slice(&s.position.to_le_bytes());
                descriptors.extend_from_slice(&s.read_time.to_le_bytes());
                descriptors.extend_from_slice(&s.chrn);
                descriptors.extend_from_slice(&[0xAB, 0xCD, s.status, 0]);
            }
        } else {
            count = t.plain.len();
            for s in &t.plain {
                area.extend_from_slice(s);
            }
        }
        area.extend_from_slice(&t.tail);
        let size = 16 + descriptors.len() + fuzzy.len() + area.len();
        out.extend_from_slice(&(size as u32).to_le_bytes());
        out.extend_from_slice(&(fuzzy.len() as u32).to_le_bytes());
        out.extend_from_slice(&(count as u16).to_le_bytes());
        out.extend_from_slice(&flags.to_le_bytes());
        out.extend_from_slice(&6250u16.to_le_bytes());
        out.push(t.cylinder | t.head << 7);
        out.push(0);
        out.extend(descriptors);
        out.extend(fuzzy);
        out.extend(area);
    }
    out
}

/// A two-track `.stx` image: a plain track 0 and a protected track 1 with an
/// ID of another track, a CRC error, a missing data field, a fuzzy sector, a
/// 1024-byte sector, a timed sector with its revision 2 timing record, a
/// deleted sector and a raw Read Track image with a sync offset.
#[must_use]
pub fn stx_protected() -> Vec<u8> {
    let sector = |r: u8, status: u8, data: Vec<u8>, fuzzy: Option<Vec<u8>>| StxSynthSector {
        chrn: [1, 0, r, if data.len() == 1024 { 3 } else { 2 }],
        status,
        position: 300 + u16::from(r) * 5000,
        read_time: 0,
        data,
        fuzzy,
    };
    let mut protected = vec![
        sector(1, 0, pattern(512, 1), None),
        sector(2, 0x08, pattern(512, 2), None),
        sector(3, 0x10, Vec::new(), None),
        sector(4, 0x80, pattern(512, 4), Some(vec![0xFF; 512])),
        sector(5, 0, pattern(1024, 5), None),
        sector(6, 0x01, pattern(512, 6), None),
        sector(7, 0x20, pattern(512, 7), None),
    ];
    protected[0].chrn[0] = 40;
    protected[5].read_time = 16_000;
    stx(&[
        StxSynthTrack {
            cylinder: 0,
            head: 0,
            sectors: None,
            plain: (1..=9).map(|i| pattern(512, i)).collect(),
            raw: None,
            tail: Vec::new(),
        },
        StxSynthTrack {
            cylinder: 1,
            head: 0,
            sectors: Some(protected),
            plain: Vec::new(),
            raw: Some((pattern(6250, 9), Some(12))),
            tail: [&[0x05, 0x00, 0x44, 0x00][..], &pattern(64, 0x66)].concat(),
        },
    ])
}
