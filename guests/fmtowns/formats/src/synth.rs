//! Synthetic discs and executables for tests and tools: an IPL sector, an
//! ISO 9660 tree, raw BIN sectors, CUE sheets, CloneCD sets and DOS MZ,
//! Phar Lap MP and P3 files. Everything is invented; never game data.

use crate::ipl::SIGNATURE;
use crate::msf::Msf;
use crate::sector::SYNC;
use crate::subq::{SUB_SIZE, crc16};

fn put16(b: &mut [u8], at: usize, v: u16) {
    b[at..at + 2].copy_from_slice(&v.to_le_bytes());
}

fn put32(b: &mut [u8], at: usize, v: u32) {
    b[at..at + 4].copy_from_slice(&v.to_le_bytes());
}

fn put(buf: &mut [u8], at: usize, len: usize, s: &str) {
    buf[at..at + len].fill(b' ');
    let n = s.len().min(len);
    buf[at..at + n].copy_from_slice(&s.as_bytes()[..n]);
}

/// An IPL sector with the signature at offset 0 followed by `CLI; HLT; JMP $`.
pub fn ipl_sector() -> Vec<u8> {
    let mut b = vec![0u8; 2048];
    b[..4].copy_from_slice(SIGNATURE);
    b[4..8].copy_from_slice(&[0xFA, 0xF4, 0xEB, 0xFD]);
    b
}

/// An IPL sector that starts with a three-byte short jump and the signature
/// at offset 3.
pub fn ipl_sector_after_jump() -> Vec<u8> {
    let mut b = vec![0u8; 2048];
    b[..3].copy_from_slice(&[0xEB, 0x04, 0x90]);
    b[3..7].copy_from_slice(SIGNATURE);
    b[7..11].copy_from_slice(&[0xFA, 0xF4, 0xEB, 0xFD]);
    b
}

struct Node {
    name: String,
    children: Vec<usize>,
    data: Option<Vec<u8>>,
    extent: u32,
}

fn both32(v: u32) -> [u8; 8] {
    let mut o = [0u8; 8];
    o[..4].copy_from_slice(&v.to_le_bytes());
    o[4..].copy_from_slice(&v.to_be_bytes());
    o
}

fn record(extent: u32, size: u32, dir: bool, name: &[u8]) -> Vec<u8> {
    let len = (33 + name.len()).next_multiple_of(2);
    let mut r = vec![0u8; len];
    r[0] = len as u8;
    r[2..10].copy_from_slice(&both32(extent));
    r[10..18].copy_from_slice(&both32(size));
    r[25] = if dir { 2 } else { 0 };
    r[28..30].copy_from_slice(&1u16.to_le_bytes());
    r[30..32].copy_from_slice(&1u16.to_be_bytes());
    r[32] = name.len() as u8;
    r[33..33 + name.len()].copy_from_slice(name);
    r
}

fn dir_sector(nodes: &[Node], at: usize, parent: usize) -> Vec<u8> {
    let mut s = Vec::new();
    s.extend(record(nodes[at].extent, 2048, true, &[0]));
    s.extend(record(nodes[parent].extent, 2048, true, &[1]));
    for &c in &nodes[at].children {
        let n = &nodes[c];
        match &n.data {
            Some(d) => {
                let name = format!("{};1", n.name);
                s.extend(record(n.extent, d.len() as u32, false, name.as_bytes()));
            }
            None => s.extend(record(n.extent, 2048, true, n.name.as_bytes())),
        }
    }
    assert!(s.len() <= 2048, "a synthetic directory fits one sector");
    s.resize(2048, 0);
    s
}

/// A cooked ISO: `system` in the system area (the IPL), a volume descriptor
/// at sector 16, then the directories and the files. `files` are
/// `/`-separated paths; directories are created from them, and entries
/// appear in the order given.
pub fn iso(system: &[u8], files: &[(&str, &[u8])]) -> Vec<u8> {
    assert!(
        system.len() <= 16 * 2048,
        "the system area holds 16 sectors"
    );
    let mut nodes = vec![Node {
        name: String::new(),
        children: Vec::new(),
        data: None,
        extent: 18,
    }];
    for (path, data) in files {
        let mut cur = 0;
        let parts: Vec<&str> = path.split('/').collect();
        for (i, part) in parts.iter().enumerate() {
            let last = i + 1 == parts.len();
            let found = nodes[cur]
                .children
                .iter()
                .copied()
                .find(|&c| nodes[c].name == *part);
            cur = match found {
                Some(c) => c,
                None => {
                    nodes.push(Node {
                        name: (*part).to_owned(),
                        children: Vec::new(),
                        data: last.then(|| data.to_vec()),
                        extent: 0,
                    });
                    let id = nodes.len() - 1;
                    nodes[cur].children.push(id);
                    id
                }
            };
        }
    }
    let mut next = 19;
    for n in nodes.iter_mut().skip(1).filter(|n| n.data.is_none()) {
        n.extent = next;
        next += 1;
    }
    for n in nodes.iter_mut().filter(|n| n.data.is_some()) {
        n.extent = next;
        next += n.data.as_ref().map_or(0, |d| d.len().div_ceil(2048)) as u32;
    }
    let mut parent = vec![0usize; nodes.len()];
    for (i, n) in nodes.iter().enumerate() {
        for &c in &n.children {
            parent[c] = i;
        }
    }
    let mut out = vec![0u8; next as usize * 2048];
    out[..system.len()].copy_from_slice(system);
    let pvd = &mut out[16 * 2048..17 * 2048];
    pvd[0] = 1;
    pvd[1..6].copy_from_slice(b"CD001");
    pvd[6] = 1;
    put(pvd, 8, 32, "FMTOWNS");
    put(pvd, 40, 32, "SYNTH_TOWNS");
    pvd[80..88].copy_from_slice(&both32(next));
    pvd[120..124].copy_from_slice(&[1, 0, 0, 1]);
    pvd[124..128].copy_from_slice(&[1, 0, 0, 1]);
    pvd[128..130].copy_from_slice(&2048u16.to_le_bytes());
    pvd[130..132].copy_from_slice(&2048u16.to_be_bytes());
    let root = record(18, 2048, true, &[0]);
    for at in [813, 830, 847, 864] {
        pvd[at..at + 16].copy_from_slice(b"0000000000000000");
    }
    pvd[156..156 + root.len()].copy_from_slice(&root);
    let term = &mut out[17 * 2048..18 * 2048];
    term[0] = 255;
    term[1..6].copy_from_slice(b"CD001");
    term[6] = 1;
    for i in 0..nodes.len() {
        let at = nodes[i].extent as usize * 2048;
        match &nodes[i].data {
            None => {
                let sec = dir_sector(&nodes, i, parent[i]);
                out[at..at + 2048].copy_from_slice(&sec);
            }
            Some(d) => out[at..at + d.len()].copy_from_slice(d),
        }
    }
    out
}

/// Raw 2352-byte sectors of `iso`: Mode 1 (`mode == 1`) or Mode 2 form 1
/// (`mode == 2`, with an 8-byte sub-header). The error codes are zero.
pub fn raw(iso: &[u8], mode: u8) -> Vec<u8> {
    let mut out = Vec::with_capacity(iso.len() / 2048 * 2352);
    for (i, sec) in iso.chunks(2048).enumerate() {
        let mut s = vec![0u8; 2352];
        s[..12].copy_from_slice(&SYNC);
        s[12..15].copy_from_slice(&Msf::from_lba(i as u32).to_bcd());
        s[15] = mode;
        let skip = if mode == 2 { 24 } else { 16 };
        s[skip..skip + sec.len()].copy_from_slice(sec);
        out.extend(s);
    }
    out
}

/// `sectors` of invented CD-DA samples, distinct per `seed`.
pub fn audio(sectors: usize, seed: u8) -> Vec<u8> {
    (0..sectors * 2352)
        .map(|i| (i as u8).wrapping_mul(7).wrapping_add(seed))
        .collect()
}

/// A CUE sheet and the files it names.
#[derive(Clone, Debug)]
pub struct CueSet {
    /// The text of the sheet.
    pub cue: String,
    /// `(file name, content)`.
    pub files: Vec<(String, Vec<u8>)>,
}

/// A data track and an audio track in two BIN files; the audio track has a
/// two-second `PREGAP` that the file does not store.
pub fn cue_two_files(iso: &[u8], audio_sectors: usize) -> CueSet {
    let cue = "FILE \"data.bin\" BINARY\n  TRACK 01 MODE1/2352\n    INDEX 01 00:00:00\n\
FILE \"audio.bin\" BINARY\n  TRACK 02 AUDIO\n    PREGAP 00:02:00\n    INDEX 01 00:00:00\n";
    CueSet {
        cue: cue.to_owned(),
        files: vec![
            ("data.bin".to_owned(), raw(iso, 1)),
            ("audio.bin".to_owned(), audio(audio_sectors, 3)),
        ],
    }
}

fn mmssff(frames: usize) -> String {
    format!(
        "{:02}:{:02}:{:02}",
        frames / 4500,
        frames / 75 % 60,
        frames % 75
    )
}

/// A data track and an audio track in one BIN file; the audio track has two
/// stored seconds of `INDEX 00` before `INDEX 01`.
pub fn cue_one_file(iso: &[u8], audio_sectors: usize) -> CueSet {
    let data = raw(iso, 1);
    let data_sectors = data.len() / 2352;
    let mut bin = data;
    bin.extend(audio(audio_sectors + 150, 5));
    let cue = format!(
        "FILE \"disc.bin\" BINARY\n  TRACK 01 MODE1/2352\n    INDEX 01 00:00:00\n  TRACK 02 AUDIO\n    INDEX 00 {}\n    INDEX 01 {}\n",
        mmssff(data_sectors),
        mmssff(data_sectors + 150)
    );
    CueSet {
        cue,
        files: vec![("disc.bin".to_owned(), bin)],
    }
}

/// A CloneCD set: the control file, the image and the optional sub-channel.
#[derive(Clone, Debug)]
pub struct CcdSet {
    /// The text of the `.ccd` file.
    pub ccd: String,
    /// The raw image.
    pub img: Vec<u8>,
    /// The sub-channel data.
    pub sub: Option<Vec<u8>>,
}

fn entry(n: usize, point: u32, control: u32, lba: i64) -> String {
    let m = Msf::from_frames((lba + 150).max(0) as u32);
    format!(
        "[Entry {n}]\nSession=1\nPoint=0x{point:02x}\nADR=0x01\nControl=0x{control:02x}\nTrackNo=0\nAMin=0\nASec=0\nAFrame=0\nALBA=-150\nZero=0\nPMin={}\nPSec={}\nPFrame={}\nPLBA={lba}\n\n",
        m.minute, m.second, m.frame
    )
}

fn q_sector(control: u8, track: u8, index: u8, rel: Msf, abs: Msf) -> [u8; SUB_SIZE] {
    let mut s = [0u8; SUB_SIZE];
    let bcd = |v: u8| ((v / 10) << 4) | (v % 10);
    let q = &mut s[12..24];
    q[0] = control << 4 | 1;
    q[1] = bcd(track);
    q[2] = bcd(index);
    q[3..6].copy_from_slice(&rel.to_bcd());
    q[7..10].copy_from_slice(&abs.to_bcd());
    let crc = !crc16(&q[..10]);
    q[10..12].copy_from_slice(&crc.to_be_bytes());
    s
}

/// A CloneCD set of a Mode 1 data track from `iso` and an audio track of
/// `audio_sectors`, with Q-channel sub-channel data when `with_sub`.
pub fn ccd_set(iso: &[u8], audio_sectors: usize, with_sub: bool) -> CcdSet {
    let mut img = raw(iso, 1);
    let data_sectors = (img.len() / 2352) as u32;
    img.extend(audio(audio_sectors, 9));
    let total = img.len() / 2352;
    let mut ccd = String::from(
        "[CloneCD]\nVersion=3\n\n[Disc]\nTocEntries=5\nSessions=1\nDataTracksScrambled=0\nCDTextLength=0\n\n[Session 1]\nPreGapMode=0\nPreGapSubC=0\n\n",
    );
    let points = [
        (0xA0, 0x04, 0),
        (0xA1, 0x04, 0),
        (0xA2, 0x04, total as i64),
        (1, 0x04, 0),
        (2, 0x00, i64::from(data_sectors)),
    ];
    for (n, (point, control, lba)) in points.into_iter().enumerate() {
        ccd.push_str(&entry(n, point, control, lba));
    }
    ccd.push_str(&format!(
        "[TRACK 1]\nMODE=1\nINDEX 1=0\n\n[TRACK 2]\nMODE=0\nINDEX 1={data_sectors}\n"
    ));
    let sub = with_sub.then(|| {
        let mut sub = Vec::with_capacity(total * SUB_SIZE);
        for lba in 0..total as u32 {
            let (control, track, start) = if lba < data_sectors {
                (4, 1, 0)
            } else {
                (0, 2, data_sectors)
            };
            sub.extend(q_sector(
                control,
                track,
                1,
                Msf::from_frames(lba - start),
                Msf::from_lba(lba),
            ));
        }
        sub
    });
    CcdSet { ccd, img, sub }
}

/// A DOS MZ file: a header with `relocs`, then `code`.
pub fn mz(code: &[u8], relocs: &[(u16, u16)], cs_ip: (u16, u16), ss_sp: (u16, u16)) -> Vec<u8> {
    let header = (0x1C + relocs.len() * 4).next_multiple_of(16);
    let total = header + code.len();
    let mut b = vec![0u8; total];
    b[..2].copy_from_slice(b"MZ");
    put16(&mut b, 2, (total % 512) as u16);
    put16(&mut b, 4, total.div_ceil(512) as u16);
    put16(&mut b, 6, relocs.len() as u16);
    put16(&mut b, 8, (header / 16) as u16);
    put16(&mut b, 10, 0x10);
    put16(&mut b, 12, 0xFFFF);
    put16(&mut b, 14, ss_sp.0);
    put16(&mut b, 16, ss_sp.1);
    put16(&mut b, 20, cs_ip.1);
    put16(&mut b, 22, cs_ip.0);
    put16(&mut b, 24, 0x1C);
    for (i, (off, seg)) in relocs.iter().enumerate() {
        put16(&mut b, 0x1C + i * 4, *off);
        put16(&mut b, 0x1C + i * 4 + 2, *seg);
    }
    b[header..].copy_from_slice(code);
    b
}

/// A Phar Lap `MP` file: the 0x20-byte header and `load`.
pub fn mp(load: &[u8], esp: u32, eip: u32) -> Vec<u8> {
    let total = 0x20 + load.len();
    let mut b = vec![0u8; total];
    b[..2].copy_from_slice(b"MP");
    put16(&mut b, 2, (total % 512) as u16);
    put16(&mut b, 4, total.div_ceil(512) as u16);
    put16(&mut b, 8, 2);
    put16(&mut b, 10, 1);
    put16(&mut b, 12, 0x100);
    put32(&mut b, 14, esp);
    put32(&mut b, 20, eip);
    put16(&mut b, 24, 0x1E);
    put16(&mut b, 28, 1);
    b[0x20..].copy_from_slice(load);
    b
}

/// What a synthetic `P3` file holds.
#[derive(Clone, Copy, Debug)]
pub struct P3Spec {
    /// Initial EIP.
    pub eip: u32,
    /// Initial ESP.
    pub esp: u32,
    /// Flat (1) or segmented (2).
    pub format_level: u16,
    /// Whether the packed flag is set.
    pub packed: bool,
    /// The minimum extra bytes.
    pub min_extra: u32,
    /// The maximum extra bytes.
    pub max_extra: u32,
}

impl Default for P3Spec {
    fn default() -> P3Spec {
        P3Spec {
            eip: 0x40,
            esp: 0x8000,
            format_level: 1,
            packed: false,
            min_extra: 0x1000,
            max_extra: 0xFFFF_FFFF,
        }
    }
}

/// A Phar Lap `P3` file: the 0x80-byte header, a run-time parameter block
/// and `load`.
pub fn p3(load: &[u8], spec: &P3Spec) -> Vec<u8> {
    let rtp = 0x80;
    let load_at = 0x98;
    let total = load_at + load.len();
    let mut b = vec![0u8; total];
    b[..2].copy_from_slice(b"P3");
    put16(&mut b, 0x02, spec.format_level);
    put16(&mut b, 0x04, 0x80);
    put32(&mut b, 0x06, total as u32);
    put32(&mut b, 0x0C, rtp as u32);
    put32(&mut b, 0x10, 0x18);
    put32(&mut b, 0x26, load_at as u32);
    put32(&mut b, 0x2A, load.len() as u32);
    put32(&mut b, 0x56, spec.min_extra);
    put32(&mut b, 0x5A, spec.max_extra);
    put32(&mut b, 0x5E, load_at as u32);
    put32(&mut b, 0x62, spec.esp);
    put16(&mut b, 0x66, 0x17);
    put32(&mut b, 0x68, spec.eip);
    put16(&mut b, 0x6C, 0x0F);
    put16(&mut b, 0x72, u16::from(spec.packed));
    put32(&mut b, 0x74, load.len() as u32 + spec.min_extra);
    put32(&mut b, 0x7C, 0x4000);
    b[rtp..rtp + 2].copy_from_slice(b"DX");
    put16(&mut b, rtp + 2, 0x10);
    put16(&mut b, rtp + 4, 0x20);
    put16(&mut b, rtp + 6, 4);
    put16(&mut b, rtp + 8, 8);
    put16(&mut b, rtp + 10, 2);
    put16(&mut b, rtp + 12, 0x400);
    put16(&mut b, rtp + 18, 1);
    b[load_at..].copy_from_slice(load);
    b
}

/// A one-page DOS stub followed by a Phar Lap file, as the extender's
/// linker binds them.
pub fn bound(phar: &[u8]) -> Vec<u8> {
    let mut b = vec![0u8; 512];
    b[..2].copy_from_slice(b"MZ");
    put16(&mut b, 4, 1);
    put16(&mut b, 8, 2);
    put16(&mut b, 24, 0x1C);
    b.extend_from_slice(phar);
    b
}
