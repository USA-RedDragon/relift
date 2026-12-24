//! Synthetic discs for tests and tools: an IP.BIN with invented ids (the
//! security code span is left zero), an ISO 9660 tree, raw BIN sectors and
//! CUE sheets. Never game data.

use crate::ip::{HARDWARE_ID, IP_SIZE_MIN};

/// What a synthetic IP.BIN holds.
#[derive(Clone, Debug)]
pub struct IpSpec {
    /// The maker id.
    pub maker: String,
    /// The product number.
    pub product: String,
    /// The version.
    pub version: String,
    /// The release date.
    pub date: String,
    /// The device information.
    pub device: String,
    /// The area symbols.
    pub areas: String,
    /// The peripheral codes.
    pub peripherals: String,
    /// The title.
    pub title: String,
    /// The IP size.
    pub ip_size: u32,
    /// The master stack.
    pub stack_master: u32,
    /// The slave stack.
    pub stack_slave: u32,
    /// The 1st read address.
    pub first_read_address: u32,
    /// The 1st read size.
    pub first_read_size: u32,
}

impl Default for IpSpec {
    fn default() -> IpSpec {
        IpSpec {
            maker: "TEST MAKER".to_owned(),
            product: "T-0000H".to_owned(),
            version: "V1.000".to_owned(),
            date: "19960101".to_owned(),
            device: "CD-1/1".to_owned(),
            areas: "JUE".to_owned(),
            peripherals: "J".to_owned(),
            title: "SYNTHETIC TEST DISC".to_owned(),
            ip_size: IP_SIZE_MIN,
            stack_master: 0x0600_4000,
            stack_slave: 0x0600_3000,
            first_read_address: 0x0600_4000,
            first_read_size: 0,
        }
    }
}

fn put(buf: &mut [u8], at: usize, len: usize, s: &str) {
    buf[at..at + len].fill(b' ');
    let n = s.len().min(len);
    buf[at..at + n].copy_from_slice(&s.as_bytes()[..n]);
}

/// An IP.BIN of `spec.ip_size` bytes: the system ID, zeroes elsewhere.
pub fn ip_bin(spec: &IpSpec) -> Vec<u8> {
    let mut b = vec![0u8; spec.ip_size as usize];
    b[..16].copy_from_slice(HARDWARE_ID);
    put(&mut b, 0x10, 16, &spec.maker);
    put(&mut b, 0x20, 10, &spec.product);
    put(&mut b, 0x2A, 6, &spec.version);
    put(&mut b, 0x30, 8, &spec.date);
    put(&mut b, 0x38, 8, &spec.device);
    put(&mut b, 0x40, 10, &spec.areas);
    put(&mut b, 0x50, 16, &spec.peripherals);
    put(&mut b, 0x60, 112, &spec.title);
    b[0xE0..0xE4].copy_from_slice(&spec.ip_size.to_be_bytes());
    b[0xE8..0xEC].copy_from_slice(&spec.stack_master.to_be_bytes());
    b[0xEC..0xF0].copy_from_slice(&spec.stack_slave.to_be_bytes());
    b[0xF0..0xF4].copy_from_slice(&spec.first_read_address.to_be_bytes());
    b[0xF4..0xF8].copy_from_slice(&spec.first_read_size.to_be_bytes());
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

/// A cooked ISO: `ip` in the system area, a volume descriptor at sector 16,
/// then the directories and the files. `files` are `/`-separated paths;
/// directories are created from them, and entries appear in the order given
/// (the 1st read file is the first root entry).
pub fn iso(ip: &[u8], files: &[(&str, &[u8])]) -> Vec<u8> {
    assert!(ip.len() <= 16 * 2048, "the IP fits the system area");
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
    out[..ip.len()].copy_from_slice(ip);
    let pvd = &mut out[16 * 2048..17 * 2048];
    pvd[0] = 1;
    pvd[1..6].copy_from_slice(b"CD001");
    pvd[6] = 1;
    put(pvd, 8, 32, "SATURN");
    put(pvd, 40, 32, "SYNTH_DISC");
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
        match &nodes[i].data {
            None => {
                let at = nodes[i].extent as usize * 2048;
                let sec = dir_sector(&nodes, i, parent[i]);
                out[at..at + 2048].copy_from_slice(&sec);
            }
            Some(d) => {
                let at = nodes[i].extent as usize * 2048;
                out[at..at + d.len()].copy_from_slice(d);
            }
        }
    }
    out
}

const SYNC: [u8; 12] = [0, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 0];

fn msf(lba: u32) -> [u8; 3] {
    let f = lba + 150;
    let bcd = |v: u32| (((v / 10) << 4) | (v % 10)) as u8;
    [bcd(f / 4500), bcd(f / 75 % 60), bcd(f % 75)]
}

/// Raw 2352-byte sectors of `iso`: Mode 1 (`mode == 1`) or Mode 2 form 1
/// (`mode == 2`, with an 8-byte subheader). The error codes are zero.
pub fn raw(iso: &[u8], mode: u8) -> Vec<u8> {
    let mut out = Vec::with_capacity(iso.len() / 2048 * 2352);
    for (i, sec) in iso.chunks(2048).enumerate() {
        let mut s = vec![0u8; 2352];
        s[..12].copy_from_slice(&SYNC);
        s[12..15].copy_from_slice(&msf(i as u32));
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
