//! Synthetic files for tests and tools: every format the crate reads, built
//! in code. Never game or ROM data; memory is a fixed pattern.

use std::io::Write;

use format198x_sinclair_zx_spectrum_sna as sna;
use format198x_sinclair_zx_spectrum_tap as tap;
use format198x_sinclair_zx_spectrum_z80 as z80;
pub use relift_diskimg::synth::{DskSector, dsk, edsk, edsk_protected};

/// A deterministic filler: byte `i` of stream `seed`.
#[must_use]
pub fn pattern(seed: u8, len: usize) -> Vec<u8> {
    (0..len)
        .map(|i| (i as u8).wrapping_mul(31).wrapping_add(seed))
        .collect()
}

/// A TAP file of `(flag, payload)` blocks, each with its right checksum.
#[must_use]
pub fn tap_file(blocks: &[(u8, Vec<u8>)]) -> Vec<u8> {
    let blocks: Vec<tap::TapBlock> = blocks
        .iter()
        .map(|(f, d)| tap::TapBlock::new(*f, d.clone()))
        .collect();
    tap::encode(&blocks).expect("the blocks are short")
}

/// The 17 payload bytes of a code header block.
#[must_use]
pub fn code_header(name: &str, length: u16, start: u16) -> Vec<u8> {
    tap::Header::new(tap::HeaderKind::Code, name, length, start, 32768)
        .block()
        .data
}

/// A TAP file holding one code file: a header block and a data block.
#[must_use]
pub fn tap_code(name: &str, code: &[u8], start: u16) -> Vec<u8> {
    let header = code_header(name, code.len() as u16, start);
    tap_file(&[(0x00, header), (0xFF, code.to_vec())])
}

/// A TZX file of `(id, payload)` blocks, version 1.20.
#[must_use]
pub fn tzx_file(blocks: &[(u8, Vec<u8>)]) -> Vec<u8> {
    let mut v = b"ZXTape!\x1a\x01\x14".to_vec();
    for (id, p) in blocks {
        v.push(*id);
        v.extend_from_slice(p);
    }
    v
}

fn le16(v: u16) -> [u8; 2] {
    v.to_le_bytes()
}

fn le24(v: usize) -> [u8; 3] {
    [v as u8, (v >> 8) as u8, (v >> 16) as u8]
}

/// Block `$10`.
#[must_use]
pub fn standard(pause_ms: u16, data: &[u8]) -> (u8, Vec<u8>) {
    let mut p = le16(pause_ms).to_vec();
    p.extend(le16(data.len() as u16));
    p.extend_from_slice(data);
    (0x10, p)
}

/// The timing fields of a turbo block.
#[derive(Clone, Copy, Debug)]
pub struct Turbo {
    /// Pilot pulse length.
    pub pilot: u16,
    /// First sync pulse.
    pub sync1: u16,
    /// Second sync pulse.
    pub sync2: u16,
    /// Zero-bit pulse.
    pub zero: u16,
    /// One-bit pulse.
    pub one: u16,
    /// Pilot pulse count.
    pub pilot_count: u16,
    /// Used bits of the last byte.
    pub used: u8,
    /// Pause after the block.
    pub pause_ms: u16,
}

/// Block `$11`.
#[must_use]
pub fn turbo(t: &Turbo, data: &[u8]) -> (u8, Vec<u8>) {
    let mut p = Vec::new();
    for w in [t.pilot, t.sync1, t.sync2, t.zero, t.one, t.pilot_count] {
        p.extend(le16(w));
    }
    p.push(t.used);
    p.extend(le16(t.pause_ms));
    p.extend(le24(data.len()));
    p.extend_from_slice(data);
    (0x11, p)
}

/// Block `$12`.
#[must_use]
pub fn pure_tone(len: u16, count: u16) -> (u8, Vec<u8>) {
    let mut p = le16(len).to_vec();
    p.extend(le16(count));
    (0x12, p)
}

/// Block `$13`.
#[must_use]
pub fn pulses(lens: &[u16]) -> (u8, Vec<u8>) {
    let mut p = vec![lens.len() as u8];
    for l in lens {
        p.extend(le16(*l));
    }
    (0x13, p)
}

/// Block `$14`.
#[must_use]
pub fn pure_data(zero: u16, one: u16, used: u8, pause_ms: u16, data: &[u8]) -> (u8, Vec<u8>) {
    let mut p = le16(zero).to_vec();
    p.extend(le16(one));
    p.push(used);
    p.extend(le16(pause_ms));
    p.extend(le24(data.len()));
    p.extend_from_slice(data);
    (0x14, p)
}

/// Block `$15`.
#[must_use]
pub fn direct(tstates_per_sample: u16, pause_ms: u16, used: u8, data: &[u8]) -> (u8, Vec<u8>) {
    let mut p = le16(tstates_per_sample).to_vec();
    p.extend(le16(pause_ms));
    p.push(used);
    p.extend(le24(data.len()));
    p.extend_from_slice(data);
    (0x15, p)
}

/// Block `$18` with raw RLE or, when `zrle`, zlib-compressed data.
#[must_use]
pub fn csw(rate: u32, pause_ms: u16, zrle: bool, pulses: u32, rle: &[u8]) -> (u8, Vec<u8>) {
    let body = if zrle {
        let mut e = flate2::write::ZlibEncoder::new(Vec::new(), flate2::Compression::default());
        e.write_all(rle).expect("a vec takes writes");
        e.finish().expect("a vec takes writes")
    } else {
        rle.to_vec()
    };
    let mut p = ((10 + body.len()) as u32).to_le_bytes().to_vec();
    p.extend(le16(pause_ms));
    p.extend(le24(rate as usize));
    p.push(if zrle { 2 } else { 1 });
    p.extend(pulses.to_le_bytes());
    p.extend(body);
    (0x18, p)
}

/// Block `$19` playing `data` as the standard ROM encoding: a pilot symbol
/// of 2168 repeated `pilot_count` times, a sync symbol, and one data symbol
/// per bit, as in the format's own example.
#[must_use]
pub fn generalized_standard(pause_ms: u16, pilot_count: u16, data: &[u8]) -> (u8, Vec<u8>) {
    let mut body = le16(pause_ms).to_vec();
    body.extend(2u32.to_le_bytes());
    body.push(2);
    body.push(2);
    body.extend((data.len() as u32 * 8).to_le_bytes());
    body.push(2);
    body.push(2);
    for (flags, a, b) in [(0u8, 2168u16, 0u16), (0, 667, 735)] {
        body.push(flags);
        body.extend(le16(a));
        body.extend(le16(b));
    }
    for (s, n) in [(0u8, pilot_count), (1, 1)] {
        body.push(s);
        body.extend(le16(n));
    }
    for (flags, a, b) in [(0u8, 855u16, 855u16), (0, 1710, 1710)] {
        body.push(flags);
        body.extend(le16(a));
        body.extend(le16(b));
    }
    body.extend_from_slice(data);
    let mut p = (body.len() as u32).to_le_bytes().to_vec();
    p.extend(body);
    (0x19, p)
}

/// Block `$20`.
#[must_use]
pub fn pause(ms: u16) -> (u8, Vec<u8>) {
    (0x20, le16(ms).to_vec())
}

/// Block `$21`.
#[must_use]
pub fn group_start(name: &str) -> (u8, Vec<u8>) {
    let mut p = vec![name.len() as u8];
    p.extend_from_slice(name.as_bytes());
    (0x21, p)
}

/// Block `$22`.
#[must_use]
pub fn group_end() -> (u8, Vec<u8>) {
    (0x22, Vec::new())
}

/// Block `$24`.
#[must_use]
pub fn loop_start(count: u16) -> (u8, Vec<u8>) {
    (0x24, le16(count).to_vec())
}

/// Block `$25`.
#[must_use]
pub fn loop_end() -> (u8, Vec<u8>) {
    (0x25, Vec::new())
}

/// Block `$2A`.
#[must_use]
pub fn stop_if_48k() -> (u8, Vec<u8>) {
    (0x2A, vec![0, 0, 0, 0])
}

/// Block `$2B`.
#[must_use]
pub fn signal_level(high: bool) -> (u8, Vec<u8>) {
    (0x2B, vec![1, 0, 0, 0, u8::from(high)])
}

/// Block `$30`.
#[must_use]
pub fn text(s: &str) -> (u8, Vec<u8>) {
    let mut p = vec![s.len() as u8];
    p.extend_from_slice(s.as_bytes());
    (0x30, p)
}

/// Block `$32` with title and author entries.
#[must_use]
pub fn archive_info(title: &str, author: &str) -> (u8, Vec<u8>) {
    let mut body = vec![2u8];
    for (k, s) in [(0u8, title), (2, author)] {
        body.push(k);
        body.push(s.len() as u8);
        body.extend_from_slice(s.as_bytes());
    }
    let mut p = le16(body.len() as u16).to_vec();
    p.extend(body);
    (0x32, p)
}

/// What a synthetic Spectrum snapshot holds.
#[derive(Clone, Debug)]
pub struct SpectrumSpec {
    /// The registers.
    pub regs: z80::Registers,
    /// The border colour.
    pub border: u8,
    /// Port `$7FFD`, for a 128K snapshot.
    pub port_7ffd: u8,
}

impl Default for SpectrumSpec {
    fn default() -> SpectrumSpec {
        SpectrumSpec {
            regs: z80::Registers {
                af: 0x1234,
                bc: 0x2345,
                de: 0x3456,
                hl: 0x4567,
                af_alt: 0x5678,
                bc_alt: 0x6789,
                de_alt: 0x789A,
                hl_alt: 0x89AB,
                ix: 0x9ABC,
                iy: 0xABCD,
                sp: 0xFF00,
                pc: 0x8000,
                i: 0x3F,
                r: 0xA5,
                iff1: true,
                iff2: true,
                im: 1,
            },
            border: 5,
            port_7ffd: 0x10,
        }
    }
}

fn banks_of(seeds: &[u8]) -> Vec<Vec<u8>> {
    seeds.iter().map(|s| pattern(*s, 0x4000)).collect()
}

/// A 48K `.z80` of version 1, optionally compressed.
#[must_use]
pub fn z80_v1(spec: &SpectrumSpec, compress: bool) -> Vec<u8> {
    let mut regs = spec.regs;
    regs.pc = regs.pc.max(1);
    let b = banks_of(&[8, 4, 5]);
    let snap = z80::Z80Snapshot {
        version: z80::Version::V1,
        registers: regs,
        border: spec.border,
        samrom: false,
        emulator_flags: 0,
        extension: Vec::new(),
        pages: vec![(8, b[0].clone()), (4, b[1].clone()), (5, b[2].clone())],
        slt: None,
    };
    snap.encode(compress).expect("the snapshot is consistent")
}

fn z80_ext(mode: u8, port_7ffd: u8, port_1ffd: Option<u8>, ay: &[u8; 16], sel: u8) -> Vec<u8> {
    let len = if port_1ffd.is_some() { 53 } else { 52 };
    let mut e = vec![0u8; len];
    e[0] = mode;
    e[1] = port_7ffd;
    e[4] = sel;
    e[5..21].copy_from_slice(ay);
    if let Some(p) = port_1ffd {
        e[52] = p;
    }
    e
}

/// A 48K `.z80` of version 3 (hardware mode 0).
#[must_use]
pub fn z80_v3_48k(spec: &SpectrumSpec) -> Vec<u8> {
    let b = banks_of(&[8, 4, 5]);
    let snap = z80::Z80Snapshot {
        version: z80::Version::V3,
        registers: spec.regs,
        border: spec.border,
        samrom: false,
        emulator_flags: 0,
        extension: z80_ext(0, 0, None, &[0; 16], 0),
        pages: vec![(8, b[0].clone()), (4, b[1].clone()), (5, b[2].clone())],
        slt: None,
    };
    snap.encode(true).expect("the snapshot is consistent")
}

/// A 128K `.z80` of version 3 (hardware mode 4) with AY registers.
#[must_use]
pub fn z80_v3_128k(spec: &SpectrumSpec) -> Vec<u8> {
    let mut ay = [0u8; 16];
    for (i, r) in ay.iter_mut().enumerate() {
        *r = 0x10 + i as u8;
    }
    let pages = (3u8..=10)
        .map(|p| (p, pattern(p, 0x4000)))
        .collect::<Vec<_>>();
    let snap = z80::Z80Snapshot {
        version: z80::Version::V3,
        registers: spec.regs,
        border: spec.border,
        samrom: false,
        emulator_flags: 0,
        extension: z80_ext(4, spec.port_7ffd, None, &ay, 7),
        pages,
        slt: None,
    };
    snap.encode(true).expect("the snapshot is consistent")
}

/// A +3 `.z80` of version 3 with the 55-byte extension (mode 7).
#[must_use]
pub fn z80_v3_plus3(spec: &SpectrumSpec, port_1ffd: u8) -> Vec<u8> {
    let pages = (3u8..=10)
        .map(|p| (p, pattern(p, 0x4000)))
        .collect::<Vec<_>>();
    let snap = z80::Z80Snapshot {
        version: z80::Version::V3Plus3,
        registers: spec.regs,
        border: spec.border,
        samrom: false,
        emulator_flags: 0,
        extension: z80_ext(7, spec.port_7ffd, Some(port_1ffd), &[0; 16], 0),
        pages,
        slt: None,
    };
    snap.encode(false).expect("the snapshot is consistent")
}

/// A 48K Spectrum `.sna`.
#[must_use]
pub fn sna_48k(spec: &SpectrumSpec) -> Vec<u8> {
    let r = spec.regs;
    let regs = sna::Registers {
        i: r.i,
        r: r.r,
        im: r.im,
        iff2: r.iff2,
        af: r.af,
        bc: r.bc,
        de: r.de,
        hl: r.hl,
        af_alt: r.af_alt,
        bc_alt: r.bc_alt,
        de_alt: r.de_alt,
        hl_alt: r.hl_alt,
        ix: r.ix,
        iy: r.iy,
        sp: r.sp,
    };
    let mut ram = Vec::new();
    for s in [5u8, 2, 0] {
        ram.extend(pattern(s, 0x4000));
    }
    sna::Sna::new_48k(regs, r.pc, spec.border, ram)
        .expect("the stack is in RAM")
        .encode()
        .expect("the snapshot is consistent")
}

/// A 128K Spectrum `.sna` with `port_7ffd` choosing the bank at `$C000`.
#[must_use]
pub fn sna_128k(spec: &SpectrumSpec) -> Vec<u8> {
    let r = spec.regs;
    let paged = spec.port_7ffd & 7;
    let mut ram = Vec::new();
    for s in [5u8, 2, paged] {
        ram.extend(pattern(s, 0x4000));
    }
    let other = (0u8..8)
        .filter(|b| ![5, 2, paged].contains(b))
        .map(|b| pattern(b, 0x4000))
        .collect();
    let s = sna::Sna {
        registers: sna::Registers {
            i: r.i,
            r: r.r,
            im: r.im,
            iff2: r.iff2,
            af: r.af,
            bc: r.bc,
            de: r.de,
            hl: r.hl,
            af_alt: r.af_alt,
            bc_alt: r.bc_alt,
            de_alt: r.de_alt,
            hl_alt: r.hl_alt,
            ix: r.ix,
            iy: r.iy,
            sp: r.sp,
        },
        border: spec.border,
        ram,
        extension: Some(sna::Extension128 {
            pc: r.pc,
            port_7ffd: spec.port_7ffd,
            trdos: 0,
            other_banks: other,
        }),
    };
    s.encode().expect("the snapshot is consistent")
}

/// What a synthetic CPC `.sna` holds.
#[derive(Clone, Debug)]
pub struct CpcSpec {
    /// Snapshot version, 1 to 3.
    pub version: u8,
    /// The CPC type byte (0, 1, 2; 4 to 6 are Plus machines).
    pub cpc_type: u8,
    /// Memory dump size in KiB (0 when only chunks carry memory).
    pub dump_kb: u16,
    /// Memory blocks to store as compressed `MEMn` chunks (version 3).
    pub mem_chunks: Vec<u8>,
    /// Add a `CPC+` chunk.
    pub plus_chunk: bool,
    /// Add an unknown chunk, to be skipped.
    pub extra_chunk: bool,
}

impl Default for CpcSpec {
    fn default() -> CpcSpec {
        CpcSpec {
            version: 3,
            cpc_type: 2,
            dump_kb: 128,
            mem_chunks: Vec::new(),
            plus_chunk: false,
            extra_chunk: false,
        }
    }
}

/// The CPC `.sna` run-length coding, `E5 n b`, runs of up to 255.
#[must_use]
pub fn cpc_rle(data: &[u8]) -> Vec<u8> {
    let mut out = Vec::new();
    let mut i = 0;
    while i < data.len() {
        let b = data[i];
        let mut n = 1;
        while i + n < data.len() && data[i + n] == b && n < 255 {
            n += 1;
        }
        if b == 0xE5 {
            if n == 1 {
                out.extend([0xE5, 0]);
            } else {
                out.extend([0xE5, n as u8, b]);
            }
        } else if n >= 4 {
            out.extend([0xE5, n as u8, b]);
        } else {
            out.extend(std::iter::repeat_n(b, n));
        }
        i += n;
    }
    out
}

/// The memory of one 64 KiB CPC block: the pattern with a run of the
/// control byte and a long run, to exercise the coding.
#[must_use]
pub fn cpc_block(seed: u8) -> Vec<u8> {
    let mut m = pattern(seed, 0x10000);
    m[100..110].fill(0xE5);
    m[200] = 0xE5;
    m[1000..1600].fill(0x42);
    m
}

/// A CPC `.sna` with every register field set to a distinct value.
#[must_use]
pub fn cpc_sna(spec: &CpcSpec) -> Vec<u8> {
    let mut h = vec![0u8; 0x100];
    h[..8].copy_from_slice(b"MV - SNA");
    h[0x10] = spec.version;
    let regs: [(usize, u8); 24] = [
        (0x11, 0x46),
        (0x12, 0x41),
        (0x13, 0x43),
        (0x14, 0x42),
        (0x15, 0x45),
        (0x16, 0x44),
        (0x17, 0x4C),
        (0x18, 0x48),
        (0x19, 0x52),
        (0x1A, 0x49),
        (0x1B, 1),
        (0x1C, 1),
        (0x1D, 0x58),
        (0x1E, 0x91),
        (0x1F, 0x59),
        (0x20, 0x92),
        (0x21, 0x00),
        (0x22, 0xBF),
        (0x23, 0x34),
        (0x24, 0x12),
        (0x25, 1),
        (0x26, 0x66),
        (0x27, 0x61),
        (0x28, 0x63),
    ];
    for (a, v) in regs {
        h[a] = v;
    }
    for (k, a) in (0x29..0x2E).enumerate() {
        h[a] = 0x20 + k as u8;
    }
    h[0x2E] = 3;
    for i in 0..17 {
        h[0x2F + i] = i as u8 + 1;
    }
    h[0x40] = 0x8E;
    h[0x41] = 0xC0;
    h[0x42] = 7;
    for i in 0..18 {
        h[0x43 + i] = 0x30 + i as u8;
    }
    h[0x55] = 7;
    h[0x56..0x5A].copy_from_slice(&[0xA0, 0xB0, 0xC0, 0x82]);
    h[0x5A] = 9;
    for i in 0..16 {
        h[0x5B + i] = 0x50 + i as u8;
    }
    h[0x6B..0x6D].copy_from_slice(&spec.dump_kb.to_le_bytes());
    if spec.version >= 2 {
        h[0x6D] = spec.cpc_type;
        h[0x6E] = 3;
        h[0x6F..0x75].copy_from_slice(&[1, 1, 1, 0, 0, 0]);
    }
    if spec.version == 3 {
        h[0x9C] = 1;
        h[0x9D] = 17;
        h[0xA1] = 0x55;
        h[0xA4] = 1;
        h[0xA9] = 10;
        h[0xAB] = 11;
        h[0xAC] = 12;
        h[0xAD] = 13;
        h[0xAE] = 14;
        h[0xAF] = 15;
        h[0xB0] = 3;
        h[0xB2] = 2;
        h[0xB3] = 40;
        h[0xB4] = 1;
    }
    for k in 0..(usize::from(spec.dump_kb) / 64) {
        h.extend(cpc_block(k as u8));
    }
    if usize::from(spec.dump_kb) % 64 != 0 {
        h.extend(pattern(9, usize::from(spec.dump_kb) % 64 * 1024));
    }
    if spec.version == 3 {
        for &k in &spec.mem_chunks {
            let body = cpc_rle(&cpc_block(k + 100));
            h.extend(format!("MEM{k}").bytes());
            h.extend((body.len() as u32).to_le_bytes());
            h.extend(body);
        }
        if spec.plus_chunk {
            h.extend(b"CPC+");
            h.extend(0u32.to_le_bytes());
        }
        if spec.extra_chunk {
            h.extend(b"XTRA");
            h.extend(3u32.to_le_bytes());
            h.extend([1, 2, 3]);
        }
    }
    h
}

/// The 128-byte AMSDOS header of a file: name, type (0 BASIC, 2 binary),
/// load address, length and entry, with the 16-bit checksum at 67.
#[must_use]
pub fn amsdos_header(name: &str, file_type: u8, load: u16, length: u16, entry: u16) -> Vec<u8> {
    let mut h = vec![0u8; 128];
    let (base, ext) = name.split_once('.').unwrap_or((name, ""));
    let field = format!("{base:<8}{ext:<3}");
    h[1..12].copy_from_slice(&field.as_bytes()[..11]);
    h[18] = file_type;
    h[21..23].copy_from_slice(&load.to_le_bytes());
    h[24..26].copy_from_slice(&length.to_le_bytes());
    h[26..28].copy_from_slice(&entry.to_le_bytes());
    h[64..66].copy_from_slice(&length.to_le_bytes());
    let sum: u16 = h[..67].iter().map(|b| u16::from(*b)).sum();
    h[67..69].copy_from_slice(&sum.to_le_bytes());
    h
}

/// The 128-byte `PLUS3DOS` header of a file with `data_len` bytes after it.
#[must_use]
pub fn plus3dos_header(basic_type: u8, data_len: u16, param1: u16, param2: u16) -> Vec<u8> {
    let mut h = vec![0u8; 128];
    h[..8].copy_from_slice(b"PLUS3DOS");
    h[8] = 0x1A;
    h[9] = 1;
    h[11..15].copy_from_slice(&(u32::from(data_len) + 128).to_le_bytes());
    h[15] = basic_type;
    h[16..18].copy_from_slice(&data_len.to_le_bytes());
    h[18..20].copy_from_slice(&param1.to_le_bytes());
    h[20..22].copy_from_slice(&param2.to_le_bytes());
    h[127] = h[..127].iter().fold(0u8, |a, b| a.wrapping_add(*b));
    h
}

/// A 40-track single-sided Extended DSK holding `files` (CP/M name `NAME.EXT`
/// and bytes) in a 64-entry directory with 1 KiB blocks, sector IDs from
/// `first_id` and `reserved` reserved tracks. Unused bytes are `$E5`.
#[must_use]
pub fn cpm_disk(first_id: u8, reserved: u8, files: &[(&str, Vec<u8>)]) -> Vec<u8> {
    let sectors = (40 - usize::from(reserved)) * 9;
    let mut logical = vec![0xE5u8; sectors * 512];
    let mut entry = 0usize;
    let mut block = 2usize;
    for (name, bytes) in files {
        let (base, ext) = name.split_once('.').unwrap_or((name, ""));
        let field = format!("{base:<8}{ext:<3}");
        let mut data = bytes.clone();
        data.resize(data.len().next_multiple_of(128), 0x1A);
        for (extent, chunk) in data.chunks(16 * 1024).enumerate() {
            let mut e = [0u8; 32];
            e[1..12].copy_from_slice(&field.as_bytes()[..11]);
            e[12] = extent as u8;
            e[15] = (chunk.len() / 128) as u8;
            for (k, part) in chunk.chunks(1024).enumerate() {
                e[16 + k] = block as u8;
                let off = block * 1024;
                logical[off..off + part.len()].copy_from_slice(part);
                block += 1;
            }
            logical[entry * 32..entry * 32 + 32].copy_from_slice(&e);
            entry += 1;
        }
    }
    let mut slots: Vec<Option<Vec<DskSector>>> = Vec::new();
    for cyl in 0..40u8 {
        let secs = (0..9u8)
            .map(|i| {
                let mut s = DskSector::new(cyl, 0, first_id + i, 2, 0);
                if cyl < reserved {
                    s.data = vec![0xE5; 512];
                } else {
                    let k = (usize::from(cyl - reserved)) * 9 + usize::from(i);
                    s.data = logical[k * 512..(k + 1) * 512].to_vec();
                }
                s
            })
            .collect();
        slots.push(Some(secs));
    }
    edsk(1, &slots)
}

/// A CPC data-format disk (sector IDs from `$C1`) holding a binary and a
/// BASIC file with AMSDOS headers and a headerless text file.
#[must_use]
pub fn cpc_data_disk() -> Vec<u8> {
    let code = pattern(3, 700);
    let basic = pattern(4, 300);
    let mut game = amsdos_header("GAME.BIN", 2, 0x4000, 700, 0x4010);
    game.extend(&code);
    let mut menu = amsdos_header("MENU.BAS", 0, 0x0170, 300, 0);
    menu.extend(&basic);
    cpm_disk(
        0xC1,
        0,
        &[
            ("GAME.BIN", game),
            ("MENU.BAS", menu),
            ("NOTES.TXT", b"hello".to_vec()),
        ],
    )
}

/// A +3 disk (sector IDs from `$01`, one reserved track) holding a BASIC
/// file and a code file with `PLUS3DOS` headers.
#[must_use]
pub fn plus3_disk() -> Vec<u8> {
    let mut prog = plus3dos_header(0, 200, 10, 200);
    prog.extend(pattern(1, 200));
    let mut code = plus3dos_header(3, 600, 0x8000, 0);
    code.extend(pattern(2, 600));
    cpm_disk(1, 1, &[("LOADER", prog), ("DATA.BIN", code)])
}

/// A ROM-sized filler that is no known ROM.
#[must_use]
pub fn unknown_rom(len: usize) -> Vec<u8> {
    pattern(77, len)
}
