//! Synthetic discs, boot files and ELF files for tests and tools; never
//! game data.

use crate::boot;
use crate::sector::{self, HIGH_DENSITY_LBA, SECTOR_COOKED, SECTOR_RAW};

const LOW_DATA_SECTORS: usize = 4;
const AUDIO_SECTORS: usize = 8;
const AUDIO_PREGAP: usize = 150;
const SYSTEM_SECTORS: usize = 16;

/// What a synthetic disc looks like.
#[derive(Clone, Debug)]
pub struct Spec {
    /// The bytes per sector of the data tracks: 2352 or 2048.
    pub sector_size: u32,
    /// The boot file name the IP.BIN gives.
    pub boot_name: String,
    /// The boot program bytes.
    pub boot: Vec<u8>,
    /// Store the boot file with the MIL-CD scrambling.
    pub scrambled: bool,
    /// The device information field.
    pub device_info: String,
    /// The software title.
    pub title: String,
    /// More files as (path, bytes); directories are made as needed, one
    /// level deep.
    pub files: Vec<(String, Vec<u8>)>,
}

impl Default for Spec {
    fn default() -> Spec {
        Spec {
            sector_size: 2352,
            boot_name: "1ST_READ.BIN".to_string(),
            boot: (0..5000u32).map(|i| (i * 7 + 3) as u8).collect(),
            scrambled: false,
            device_info: "0000 GD-ROM1/1".to_string(),
            title: "SYNTHETIC DISC".to_string(),
            files: vec![("DATA/NOTE.TXT".to_string(), b"hello disc".to_vec())],
        }
    }
}

/// A disc as text sheets and track files.
#[derive(Clone, Debug)]
pub struct Set {
    /// The GDI text.
    pub gdi: String,
    /// The cue sheet text of the same disc.
    pub cue: String,
    /// The GDI track files by name.
    pub gdi_files: Vec<(String, Vec<u8>)>,
    /// The cue track files by name.
    pub cue_files: Vec<(String, Vec<u8>)>,
    /// The IP.BIN bytes.
    pub ip_bin: Vec<u8>,
}

fn pad(text: &str, len: usize) -> Vec<u8> {
    let mut v = text.as_bytes().to_vec();
    v.resize(len, b' ');
    v
}

/// Builds a 0x8000 byte IP.BIN.
pub fn ip_bin(spec: &Spec) -> Vec<u8> {
    let mut b = vec![0u8; 0x8000];
    let mut put =
        |at: usize, text: &str, len: usize| b[at..at + len].copy_from_slice(&pad(text, len));
    put(0, "SEGA SEGAKATANA", 16);
    put(0x10, "SEGA ENTERPRISES", 16);
    put(0x20, &spec.device_info, 16);
    put(0x30, "JUE", 8);
    put(0x38, "E000F10", 8);
    put(0x40, "T-0001", 10);
    put(0x4A, "V1.000", 6);
    put(0x50, "20001231", 16);
    put(0x60, &spec.boot_name, 16);
    put(0x70, "SYNTH LABS", 16);
    put(0x80, &spec.title, 128);
    b
}

fn both32(v: u32) -> [u8; 8] {
    let mut o = [0u8; 8];
    o[..4].copy_from_slice(&v.to_le_bytes());
    o[4..].copy_from_slice(&v.to_be_bytes());
    o
}

fn dir_record(name: &[u8], lba: u32, size: u32, directory: bool) -> Vec<u8> {
    let mut len = 33 + name.len();
    len += len % 2;
    let mut r = vec![0u8; len];
    r[0] = len as u8;
    r[2..10].copy_from_slice(&both32(lba));
    r[10..18].copy_from_slice(&both32(size));
    r[25] = if directory { 2 } else { 0 };
    r[28..30].copy_from_slice(&1u16.to_le_bytes());
    r[30..32].copy_from_slice(&1u16.to_be_bytes());
    r[32] = name.len() as u8;
    r[33..33 + name.len()].copy_from_slice(name);
    r
}

fn directory(self_lba: u32, parent_lba: u32, entries: &[Vec<u8>]) -> Vec<u8> {
    let mut out = dir_record(&[0], self_lba, SECTOR_COOKED as u32, true);
    out.extend(dir_record(&[1], parent_lba, SECTOR_COOKED as u32, true));
    for e in entries {
        if out.len() + e.len() > SECTOR_COOKED {
            let fill = SECTOR_COOKED - out.len();
            out.extend(std::iter::repeat_n(0, fill));
        }
        out.extend_from_slice(e);
    }
    out.resize(out.len().div_ceil(SECTOR_COOKED) * SECTOR_COOKED, 0);
    out
}

fn sectors_for(len: usize) -> usize {
    len.div_ceil(SECTOR_COOKED).max(1)
}

fn volume(spec: &Spec, base: u32, boot_file: &[u8]) -> Vec<u8> {
    let ip = ip_bin(spec);
    let mut names: Vec<String> = Vec::new();
    for (path, _) in &spec.files {
        if let Some((dir, _)) = path.split_once('/')
            && !names.iter().any(|n| n == dir)
        {
            names.push(dir.to_string());
        }
    }
    let root_lba = base + SYSTEM_SECTORS as u32 + 2;
    let mut next = root_lba + 1;
    let mut dir_lba = Vec::new();
    for _ in &names {
        dir_lba.push(next);
        next += 1;
    }
    let mut payload: Vec<(u32, Vec<u8>)> = Vec::new();
    let mut root_entries = Vec::new();
    let boot_lba = next;
    next += sectors_for(boot_file.len()) as u32;
    root_entries.push((
        spec.boot_name.clone(),
        dir_record(
            format!("{};1", spec.boot_name).as_bytes(),
            boot_lba,
            boot_file.len() as u32,
            false,
        ),
    ));
    payload.push((boot_lba, boot_file.to_vec()));
    let mut sub: Vec<Vec<Vec<u8>>> = vec![Vec::new(); names.len()];
    for (path, bytes) in &spec.files {
        let lba = next;
        next += sectors_for(bytes.len()) as u32;
        payload.push((lba, bytes.clone()));
        match path.split_once('/') {
            Some((dir, file)) => {
                let i = names.iter().position(|n| n == dir).unwrap_or(0);
                sub[i].push(dir_record(
                    format!("{file};1").as_bytes(),
                    lba,
                    bytes.len() as u32,
                    false,
                ));
            }
            None => root_entries.push((
                path.clone(),
                dir_record(
                    format!("{path};1").as_bytes(),
                    lba,
                    bytes.len() as u32,
                    false,
                ),
            )),
        }
    }
    let mut records: Vec<Vec<u8>> = root_entries.into_iter().map(|(_, r)| r).collect();
    for (n, lba) in names.iter().zip(&dir_lba) {
        records.push(dir_record(n.as_bytes(), *lba, SECTOR_COOKED as u32, true));
    }
    let total = (next - base) as usize;
    let mut v = vec![0u8; total * SECTOR_COOKED];
    v[..ip.len()].copy_from_slice(&ip);
    let pvd = SYSTEM_SECTORS * SECTOR_COOKED;
    v[pvd] = 1;
    v[pvd + 1..pvd + 6].copy_from_slice(b"CD001");
    v[pvd + 6] = 1;
    v[pvd + 40..pvd + 72].copy_from_slice(&pad("SYNTH_VOLUME", 32));
    v[pvd + 80..pvd + 88].copy_from_slice(&both32(total as u32));
    v[pvd + 128..pvd + 130].copy_from_slice(&2048u16.to_le_bytes());
    v[pvd + 130..pvd + 132].copy_from_slice(&2048u16.to_be_bytes());
    let root = dir_record(&[0], root_lba, SECTOR_COOKED as u32, true);
    v[pvd + 156..pvd + 156 + root.len()].copy_from_slice(&root);
    let term = pvd + SECTOR_COOKED;
    v[term] = 255;
    v[term + 1..term + 6].copy_from_slice(b"CD001");
    v[term + 6] = 1;
    let mut place = |lba: u32, bytes: &[u8]| {
        let at = (lba - base) as usize * SECTOR_COOKED;
        v[at..at + bytes.len()].copy_from_slice(bytes);
    };
    place(root_lba, &directory(root_lba, root_lba, &records));
    for ((_, lba), entries) in names.iter().zip(&dir_lba).zip(&sub) {
        place(*lba, &directory(*lba, root_lba, entries));
    }
    for (lba, bytes) in &payload {
        place(*lba, bytes);
    }
    v
}

fn track_bytes(first_lba: u32, user: &[u8], sector_size: u32) -> Vec<u8> {
    let mut out = Vec::new();
    for (i, chunk) in user.chunks(SECTOR_COOKED).enumerate() {
        if sector_size == SECTOR_RAW as u32 {
            out.extend(sector::encode_mode1(first_lba + i as u32, chunk));
        } else {
            let mut s = chunk.to_vec();
            s.resize(SECTOR_COOKED, 0);
            out.extend(s);
        }
    }
    out
}

fn audio(sectors: usize) -> Vec<u8> {
    (0..sectors * SECTOR_RAW).map(|i| (i % 251) as u8).collect()
}

/// Builds the GDI and cue forms of a disc: a low-density data track, an
/// audio track and a high-density data track holding the volume.
pub fn disc(spec: &Spec) -> Set {
    let boot_file = if spec.scrambled {
        boot::scramble(&spec.boot)
    } else {
        spec.boot.clone()
    };
    let vol = volume(spec, HIGH_DENSITY_LBA, &boot_file);
    let t1 = track_bytes(
        0,
        &vec![0u8; LOW_DATA_SECTORS * SECTOR_COOKED],
        spec.sector_size,
    );
    let t3 = track_bytes(HIGH_DENSITY_LBA, &vol, spec.sector_size);
    let a = audio(AUDIO_SECTORS);
    let a_lba = LOW_DATA_SECTORS + AUDIO_PREGAP;
    let size = spec.sector_size;
    let gdi = format!(
        "3\n1 0 4 {size} \"track01.bin\" 0\n2 {a_lba} 0 2352 track02.raw 0\n3 {HIGH_DENSITY_LBA} 4 {size} \"track03.bin\" 0\n"
    );
    let mut cue_audio = audio(AUDIO_PREGAP);
    cue_audio.extend_from_slice(&a);
    let mode = if size == 2352 {
        "MODE1/2352"
    } else {
        "MODE1/2048"
    };
    let cue = format!(
        "REM SINGLE-DENSITY AREA\nFILE \"disc (Track 1).bin\" BINARY\n  TRACK 01 {mode}\n    INDEX 01 00:00:00\nFILE \"disc (Track 2).bin\" BINARY\n  TRACK 02 AUDIO\n    INDEX 00 00:00:00\n    INDEX 01 00:02:00\nREM HIGH-DENSITY AREA\nFILE \"disc (Track 3).bin\" BINARY\n  TRACK 03 {mode}\n    INDEX 01 00:00:00\n"
    );
    Set {
        gdi,
        cue,
        gdi_files: vec![
            ("track01.bin".into(), t1.clone()),
            ("track02.raw".into(), a),
            ("track03.bin".into(), t3.clone()),
        ],
        cue_files: vec![
            ("disc (Track 1).bin".into(), t1),
            ("disc (Track 2).bin".into(), cue_audio),
            ("disc (Track 3).bin".into(), t3),
        ],
        ip_bin: ip_bin(spec),
    }
}

/// One segment of a synthetic ELF: virtual address, bytes, extra zero bytes.
pub type ElfSegment = (u32, Vec<u8>, u32);

/// Builds an ELF32 little-endian executable with `machine` and one `PT_LOAD`
/// per segment.
pub fn elf(machine: u16, entry: u32, segments: &[ElfSegment]) -> Vec<u8> {
    let phoff = 52usize;
    let mut body = phoff + 32 * segments.len();
    let mut out = vec![0u8; body];
    out[..4].copy_from_slice(b"\x7FELF");
    out[4] = 1;
    out[5] = 1;
    out[6] = 1;
    out[16..18].copy_from_slice(&2u16.to_le_bytes());
    out[18..20].copy_from_slice(&machine.to_le_bytes());
    out[20..24].copy_from_slice(&1u32.to_le_bytes());
    out[24..28].copy_from_slice(&entry.to_le_bytes());
    out[28..32].copy_from_slice(&(phoff as u32).to_le_bytes());
    out[40..42].copy_from_slice(&52u16.to_le_bytes());
    out[42..44].copy_from_slice(&32u16.to_le_bytes());
    out[44..46].copy_from_slice(&(segments.len() as u16).to_le_bytes());
    for (i, (vaddr, data, extra)) in segments.iter().enumerate() {
        let at = phoff + 32 * i;
        let words = [
            1u32,
            body as u32,
            *vaddr,
            *vaddr & 0x1FFF_FFFF,
            data.len() as u32,
            data.len() as u32 + extra,
            5,
            4,
        ];
        for (j, word) in words.iter().enumerate() {
            out[at + 4 * j..at + 4 * j + 4].copy_from_slice(&word.to_le_bytes());
        }
        out.extend_from_slice(data);
        body += data.len();
    }
    out
}

/// A synthetic, structurally valid boot ROM: 2 MiB of a made-up
/// pseudo-random pattern whose first halfword is a plausible instruction,
/// with `banner` (when given) placed as a text line at offset 0x1000.
/// Nothing in it is, or derives from, a real ROM.
pub fn boot_rom(banner: Option<&str>) -> Vec<u8> {
    let mut state = 0x1234_5678u32;
    let mut rom: Vec<u8> = (0..crate::bootrom::ROM_LEN)
        .map(|_| {
            state = state.wrapping_mul(1_664_525).wrapping_add(1_013_904_223);
            (state >> 24) as u8
        })
        .collect();
    rom[..2].copy_from_slice(&0xE001u16.to_le_bytes());
    if let Some(text) = banner {
        rom[0x1000..0x1000 + text.len()].copy_from_slice(text.as_bytes());
        rom[0x1000 + text.len()] = 0;
    }
    rom
}

/// What a synthetic flash holds.
#[derive(Clone, Debug)]
pub struct FlashSpec {
    /// The first five bytes of partition 0.
    pub region_code: [u8; 5],
    /// The version byte of the block allocated partitions.
    pub version: u8,
    /// Blocks as (partition, logical id, payload), allocated in order.
    pub blocks: Vec<(u8, u16, Vec<u8>)>,
}

impl Default for FlashSpec {
    fn default() -> FlashSpec {
        FlashSpec {
            region_code: *b"00110",
            version: 0,
            blocks: vec![
                (
                    2,
                    5,
                    vec![0, 0, 0, 0, 0xFF, 1, 0, 0, 0xFF, 0xFF, 0xFF, 0xFF],
                ),
                (3, 0x40, b"synthetic settings".to_vec()),
                (3, 0x40, b"newer synthetic settings".to_vec()),
            ],
        }
    }
}

/// A synthetic 128 KiB flash image of `spec`.
///
/// # Panics
///
/// A payload is over 60 bytes or a block names a partition that is not 2
/// to 4.
pub fn flash(spec: &FlashSpec) -> Vec<u8> {
    use crate::flash::{PARTITIONS, assemble, block, partition};
    let mut parts = Vec::new();
    let mut p0 = vec![0xFFu8; PARTITIONS[0].size];
    p0[..5].copy_from_slice(&spec.region_code);
    parts.push((0, p0));
    parts.push((1, vec![0u8; PARTITIONS[1].size]));
    for id in 2..=4u8 {
        let blocks: Vec<_> = spec
            .blocks
            .iter()
            .filter(|(p, _, _)| *p == id)
            .map(|(_, bid, data)| block(*bid, data).expect("payload fits"))
            .collect();
        parts.push((id, partition(id, spec.version, &blocks).expect("partition")));
    }
    assemble(&parts).expect("assemble")
}
