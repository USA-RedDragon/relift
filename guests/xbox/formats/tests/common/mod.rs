//! Synthetic XBE and XISO builders for the tests. Every fixture is made
//! here from made-up values; no file from a disc is used.

#![allow(dead_code)]

/// The base address the synthetic XBEs load at.
pub const BASE: u32 = 0x10000;
/// The header region size of the synthetic XBEs.
pub const HEADERS: u32 = 0x1000;

/// One synthetic section.
pub struct Sec {
    pub name: &'static str,
    pub flags: u32,
    pub va: u32,
    pub vsize: u32,
    pub data: Vec<u8>,
    pub digest: [u8; 20],
}

/// What a synthetic XBE holds.
pub struct XbeSpec {
    pub entry: u32,
    pub entry_key: u32,
    pub thunk_key: u32,
    pub thunk_addr: u32,
    pub tls_addr: u32,
    pub sections: Vec<Sec>,
    pub title: &'static str,
    pub title_id: u32,
    pub libraries: Vec<([u8; 8], u16, u16, u16, u16)>,
}

fn put32(f: &mut [u8], off: usize, v: u32) {
    f[off..off + 4].copy_from_slice(&v.to_le_bytes());
}

fn put16(f: &mut [u8], off: usize, v: u16) {
    f[off..off + 2].copy_from_slice(&v.to_le_bytes());
}

fn words(ws: &[u32]) -> Vec<u8> {
    ws.iter().flat_map(|w| w.to_le_bytes()).collect()
}

/// Offsets in the header region of the structures [`build_xbe`] writes.
pub const CERT: usize = 0x178;
pub const SECTION_HEADERS: usize = 0x348;
pub const NAMES: usize = 0x500;
pub const LIBS: usize = 0x600;
pub const DEBUG_PATH: usize = 0x700;
pub const DEBUG_FILE: usize = 0x780;
pub const DEBUG_FILE_UTF16: usize = 0x7C0;
pub const LOGO: usize = 0x800;
pub const LOGO_SIZE: usize = 0x20;

/// The default spec: three sections, a TLS directory with two callbacks,
/// a kernel thunk table of four ordinals and three libraries.
pub fn spec() -> XbeSpec {
    let mut text = vec![0x90u8; 0x100];
    text[0] = 0xC3;
    let mut rdata = vec![0u8; 0x400];
    rdata[0..20].copy_from_slice(&words(&[
        0x8000_0001,
        0x8000_0031,
        0x8000_00BB,
        0x8000_0042,
        0,
    ]));
    rdata[0x100..0x118].copy_from_slice(&words(&[0x12300, 0x12310, 0x13000, 0x12200, 0x40, 0]));
    rdata[0x200..0x20C].copy_from_slice(&words(&[0x11010, 0x11020, 0]));
    rdata[0x300..0x310].copy_from_slice(b"tls-template-16b");
    let data = vec![0x5Au8; 0x10];
    XbeSpec {
        entry: 0x11000,
        entry_key: 0xA8FC_57AB,
        thunk_key: 0x5B6D_40B6,
        thunk_addr: 0x12000,
        tls_addr: 0x12100,
        sections: vec![
            Sec {
                name: ".text",
                flags: 0x6,
                va: 0x11000,
                vsize: 0x200,
                data: text,
                digest: [0x11; 20],
            },
            Sec {
                name: ".rdata",
                flags: 0x2,
                va: 0x12000,
                vsize: 0x400,
                data: rdata,
                digest: [0x22; 20],
            },
            Sec {
                name: ".data",
                flags: 0x3 | 0x10 | 0x20,
                va: 0x13000,
                vsize: 0x1000,
                data,
                digest: [0x33; 20],
            },
        ],
        title: "Synthetic Test Title",
        title_id: 0x5445_0001,
        libraries: vec![
            (*b"XAPILIB\0", 1, 0, 5849, 0x4001),
            (*b"XBOXKRNL", 1, 0, 5849, 0x8000),
            (*b"D3D8\0\0\0\0", 1, 0, 5849, 0x2003),
        ],
    }
}

/// Writes an XBE from `s`.
pub fn build_xbe(s: &XbeSpec) -> Vec<u8> {
    let mut raw_at = HEADERS as usize;
    let mut f = vec![0u8; raw_at];
    f[..4].copy_from_slice(b"XBEH");
    for (i, b) in f[4..0x104].iter_mut().enumerate() {
        *b = i as u8;
    }
    put32(&mut f, 0x104, BASE);
    put32(&mut f, 0x108, HEADERS);
    put32(&mut f, 0x10C, 0x4000);
    put32(&mut f, 0x110, 0x178);
    put32(&mut f, 0x114, 0x3C00_0000);
    put32(&mut f, 0x118, BASE + CERT as u32);
    put32(&mut f, 0x11C, s.sections.len() as u32);
    put32(&mut f, 0x120, BASE + SECTION_HEADERS as u32);
    put32(&mut f, 0x124, 0x5);
    put32(&mut f, 0x128, s.entry ^ s.entry_key);
    put32(&mut f, 0x12C, s.tls_addr);
    put32(&mut f, 0x130, 0x10000);
    put32(&mut f, 0x134, 0x100000);
    put32(&mut f, 0x138, 0x1000);
    put32(&mut f, 0x13C, 0x400000);
    put32(&mut f, 0x140, 0x5000);
    put32(&mut f, 0x144, 0xC0FFEE);
    put32(&mut f, 0x148, 0x3BFF_FFFF);
    put32(&mut f, 0x14C, BASE + DEBUG_PATH as u32);
    put32(&mut f, 0x150, BASE + DEBUG_FILE as u32);
    put32(&mut f, 0x154, BASE + DEBUG_FILE_UTF16 as u32);
    put32(&mut f, 0x158, s.thunk_addr ^ s.thunk_key);
    put32(&mut f, 0x15C, 0);
    put32(&mut f, 0x160, s.libraries.len() as u32);
    put32(&mut f, 0x164, BASE + LIBS as u32);
    put32(&mut f, 0x168, BASE + LIBS as u32 + 16);
    put32(&mut f, 0x16C, BASE + LIBS as u32);
    put32(&mut f, 0x170, BASE + LOGO as u32);
    put32(&mut f, 0x174, LOGO_SIZE as u32);

    put32(&mut f, CERT, 0x1D0);
    put32(&mut f, CERT + 4, 0x3C00_0001);
    put32(&mut f, CERT + 8, s.title_id);
    for (i, u) in s.title.encode_utf16().take(40).enumerate() {
        put16(&mut f, CERT + 0xC + 2 * i, u);
    }
    for i in 0..16 {
        put32(&mut f, CERT + 0x5C + 4 * i, 0x100 + i as u32);
    }
    put32(&mut f, CERT + 0x9C, 0x8000_0007);
    put32(&mut f, CERT + 0xA0, 0x1);
    put32(&mut f, CERT + 0xA4, 0x2);
    put32(&mut f, CERT + 0xA8, 1);
    put32(&mut f, CERT + 0xAC, 3);
    for b in &mut f[CERT + 0xB0..CERT + 0x1D0] {
        *b = 0xAA;
    }

    let mut name_at = NAMES;
    for (i, sec) in s.sections.iter().enumerate() {
        let h = SECTION_HEADERS + i * 0x38;
        let raw_size = sec.data.len();
        put32(&mut f, h, sec.flags);
        put32(&mut f, h + 4, sec.va);
        put32(&mut f, h + 8, sec.vsize);
        put32(&mut f, h + 0xC, raw_at as u32);
        put32(&mut f, h + 0x10, raw_size as u32);
        put32(&mut f, h + 0x14, BASE + name_at as u32);
        put32(&mut f, h + 0x18, i as u32);
        put32(&mut f, h + 0x1C, BASE + 0x900 + 2 * i as u32);
        put32(&mut f, h + 0x20, BASE + 0x902 + 2 * i as u32);
        f[h + 0x24..h + 0x38].copy_from_slice(&sec.digest);
        f[name_at..name_at + sec.name.len()].copy_from_slice(sec.name.as_bytes());
        name_at += sec.name.len() + 1;
        raw_at += raw_size;
    }
    for (i, (name, major, minor, build, flags)) in s.libraries.iter().enumerate() {
        let at = LIBS + 16 * i;
        f[at..at + 8].copy_from_slice(name);
        put16(&mut f, at + 8, *major);
        put16(&mut f, at + 10, *minor);
        put16(&mut f, at + 12, *build);
        put16(&mut f, at + 14, *flags);
    }
    let path = b"X:\\synthetic\\build\\test.exe";
    f[DEBUG_PATH..DEBUG_PATH + path.len()].copy_from_slice(path);
    f[DEBUG_FILE..DEBUG_FILE + 8].copy_from_slice(b"test.exe");
    for (i, u) in "test.exe".encode_utf16().enumerate() {
        put16(&mut f, DEBUG_FILE_UTF16 + 2 * i, u);
    }
    for (i, b) in f[LOGO..LOGO + LOGO_SIZE].iter_mut().enumerate() {
        *b = 0xF0 | i as u8;
    }
    for sec in &s.sections {
        f.extend_from_slice(&sec.data);
    }
    f
}

/// One node of a synthetic XISO tree.
pub enum Node {
    File(&'static str, Vec<u8>),
    Dir(&'static str, Vec<Node>),
}

impl Node {
    fn name(&self) -> &'static str {
        match self {
            Node::File(n, _) | Node::Dir(n, _) => n,
        }
    }
}

const SECTOR: usize = 2048;

struct Placed {
    name: &'static str,
    dir: bool,
    sector: u32,
    size: u32,
}

fn preorder(
    lo: usize,
    hi: usize,
    out: &mut Vec<(usize, Option<usize>, Option<usize>)>,
) -> Option<usize> {
    if lo >= hi {
        return None;
    }
    let mid = (lo + hi) / 2;
    let slot = out.len();
    out.push((mid, None, None));
    let l = preorder(lo, mid, out);
    let r = preorder(mid + 1, hi, out);
    out[slot].1 = l;
    out[slot].2 = r;
    Some(slot)
}

fn table_bytes(entries: &[Placed]) -> Vec<u8> {
    let mut sorted: Vec<&Placed> = entries.iter().collect();
    sorted.sort_by_key(|p| p.name.to_ascii_uppercase());
    let mut order = Vec::new();
    preorder(0, sorted.len(), &mut order);
    let mut offs = Vec::new();
    let mut at = 0usize;
    for (idx, _, _) in &order {
        let len = (14 + sorted[*idx].name.len() + 3) & !3;
        if at / SECTOR != (at + len - 1) / SECTOR {
            at = at.div_ceil(SECTOR) * SECTOR;
        }
        offs.push(at);
        at += len;
    }
    let mut t = vec![0xFFu8; at.div_ceil(SECTOR).max(1) * SECTOR];
    for (k, (idx, l, r)) in order.iter().enumerate() {
        let p = sorted[*idx];
        let o = offs[k];
        let l = l.map_or(0, |s| offs[s] / 4) as u16;
        let r = r.map_or(0, |s| offs[s] / 4) as u16;
        t[o..o + 2].copy_from_slice(&l.to_le_bytes());
        t[o + 2..o + 4].copy_from_slice(&r.to_le_bytes());
        t[o + 4..o + 8].copy_from_slice(&p.sector.to_le_bytes());
        t[o + 8..o + 12].copy_from_slice(&p.size.to_le_bytes());
        t[o + 12] = if p.dir { 0x10 } else { 0x20 };
        t[o + 13] = p.name.len() as u8;
        t[o + 14..o + 14 + p.name.len()].copy_from_slice(p.name.as_bytes());
        let end = (o + 14 + p.name.len() + 3) & !3;
        for b in &mut t[o + 14 + p.name.len()..end] {
            *b = 0xFF;
        }
    }
    t
}

fn alloc(img: &mut Vec<u8>, bytes: &[u8]) -> u32 {
    let sector = img.len() / SECTOR;
    img.extend_from_slice(bytes);
    let pad = img.len().div_ceil(SECTOR) * SECTOR;
    img.resize(pad, 0);
    sector as u32
}

fn place_dir(img: &mut Vec<u8>, nodes: &[Node]) -> (u32, u32) {
    if nodes.is_empty() {
        return (0, 0);
    }
    let mut placed = Vec::new();
    for n in nodes {
        match n {
            Node::File(name, data) => {
                let sector = if data.is_empty() { 0 } else { alloc(img, data) };
                placed.push(Placed {
                    name,
                    dir: false,
                    sector,
                    size: data.len() as u32,
                });
            }
            Node::Dir(name, kids) => {
                let (sector, size) = place_dir(img, kids);
                placed.push(Placed {
                    name,
                    dir: true,
                    sector,
                    size,
                });
            }
        }
    }
    let t = table_bytes(&placed);
    let size = t.len() as u32;
    (alloc(img, &t), size)
}

/// Writes a plain XISO (game partition at 0) holding `root`.
pub fn build_xiso(root: &[Node]) -> Vec<u8> {
    let mut img = vec![0u8; 33 * SECTOR];
    let (sector, size) = place_dir(&mut img, root);
    let vd = 32 * SECTOR;
    img[vd..vd + 20].copy_from_slice(b"MICROSOFT*XBOX*MEDIA");
    img[vd + 0x14..vd + 0x18].copy_from_slice(&sector.to_le_bytes());
    img[vd + 0x18..vd + 0x1C].copy_from_slice(&size.to_le_bytes());
    img[vd + 0x1C..vd + 0x24].copy_from_slice(&0x01D0_0000_1234_5678u64.to_le_bytes());
    img[vd + 0x7EC..vd + 0x800].copy_from_slice(b"MICROSOFT*XBOX*MEDIA");
    img
}

/// The default tree: files at the root, nested directories, an empty
/// directory, an empty file and a directory big enough to need two
/// sectors of table.
pub fn tree() -> Vec<Node> {
    let many: Vec<Node> = (0..120)
        .map(|i| {
            Node::File(
                Box::leak(format!("file_{i:03}.bin").into_boxed_str()),
                vec![i as u8; i + 1],
            )
        })
        .collect();
    vec![
        Node::File("default.xbe", b"XBEH-not-really".to_vec()),
        Node::File("Readme.TXT", b"hello from a synthetic disc".to_vec()),
        Node::File("empty.dat", Vec::new()),
        Node::Dir(
            "Media",
            vec![
                Node::File("Big.bin", (0..5000u32).map(|i| (i * 7) as u8).collect()),
                Node::Dir(
                    "Sub",
                    vec![
                        Node::File("deep.txt", b"deep".to_vec()),
                        Node::Dir("Void", vec![]),
                    ],
                ),
            ],
        ),
        Node::Dir("Many", many),
    ]
}

/// A fixed-seed xorshift64 generator.
pub struct Rng(pub u64);

impl Rng {
    pub fn next(&mut self) -> u64 {
        let mut x = self.0;
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        self.0 = x;
        x
    }

    pub fn below(&mut self, n: usize) -> usize {
        (self.next() % n as u64) as usize
    }
}
