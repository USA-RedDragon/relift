//! Synthetic CD-i images and modules for tests: a tree of files and
//! directories laid out into 2048-byte blocks behind a message area, a
//! disc label and a path table, wrapped into raw, stripped or cooked
//! sectors; and OS-9 modules with computed parity and CRC.

use cdrom_xa::sector::{
    COOKED_SECTOR_SIZE, FORM2_PAYLOAD_SIZE, RAW_SECTOR_SIZE, SUBMODE_DATA, SUBMODE_EOF,
    SUBMODE_EOR, SUBMODE_FORM2, SYNC_PATTERN, Subheader, build_mode2_form1_sector, lba_to_msf,
    regenerate_mode2_form2_edc,
};

use crate::image::SectorLayout;
use crate::module::{HEADER_LEN, ModuleType, crc24, header_parity};

/// A node of the synthetic tree.
pub enum Node {
    /// A file with its bytes, in Form 1 sectors.
    File(String, Vec<u8>),
    /// A file with its bytes, in Form 2 sectors.
    Form2(String, Vec<u8>),
    /// A file whose sectors are separated by `gap` sectors of another file
    /// number: name, bytes, gap.
    Interleaved(String, Vec<u8>, u8),
    /// A directory with children.
    Dir(String, Vec<Node>),
}

/// The parameters of an image.
pub struct Spec {
    /// The volume identifier.
    pub volume_id: String,
    /// The application identifier.
    pub application: String,
    /// The root's children.
    pub root: Vec<Node>,
    /// The sector layout to write.
    pub layout: SectorLayout,
}

impl Default for Spec {
    fn default() -> Self {
        Self {
            volume_id: "SYNTH".to_owned(),
            application: "/cdi/boot".to_owned(),
            root: Vec::new(),
            layout: SectorLayout::Cooked2048,
        }
    }
}

struct Blk {
    data: Vec<u8>,
    file: u8,
    form2: bool,
}

enum Kid {
    File {
        name: String,
        data: Vec<u8>,
        form2: bool,
        gap: u8,
        number: u8,
    },
    Dir(usize),
}

struct Dir {
    name: String,
    parent: usize,
    kids: Vec<Kid>,
    block: u32,
}

fn plan(nodes: &[Node], parent: usize, name: &str, dirs: &mut Vec<Dir>, number: &mut u8) -> usize {
    let me = dirs.len();
    dirs.push(Dir {
        name: name.to_owned(),
        parent,
        kids: Vec::new(),
        block: 0,
    });
    let mut kids = Vec::new();
    for n in nodes {
        if !matches!(n, Node::Dir(..)) {
            *number += 1;
        }
        match n {
            Node::File(nm, d) => kids.push(Kid::File {
                name: nm.clone(),
                data: d.clone(),
                form2: false,
                gap: 0,
                number: *number,
            }),
            Node::Form2(nm, d) => kids.push(Kid::File {
                name: nm.clone(),
                data: d.clone(),
                form2: true,
                gap: 0,
                number: *number,
            }),
            Node::Interleaved(nm, d, g) => kids.push(Kid::File {
                name: nm.clone(),
                data: d.clone(),
                form2: false,
                gap: *g,
                number: *number,
            }),
            Node::Dir(nm, k) => {
                let i = plan(k, me, nm, dirs, number);
                kids.push(Kid::Dir(i));
            }
        }
    }
    dirs[me].kids = kids;
    me
}

fn record(
    name: &[u8],
    block: u32,
    size: u32,
    interleave: [u8; 2],
    attrs: u16,
    number: u8,
) -> Vec<u8> {
    let n = name.len();
    let pad = usize::from(n.is_multiple_of(2));
    let len = 43 + n + pad;
    let mut r = vec![0u8; len];
    r[0] = len as u8;
    r[6..10].copy_from_slice(&block.to_be_bytes());
    r[14..18].copy_from_slice(&size.to_be_bytes());
    r[18..24].copy_from_slice(&[93, 12, 25, 10, 30, 0]);
    r[26..28].copy_from_slice(&interleave);
    r[32] = n as u8;
    r[33..33 + n].copy_from_slice(name);
    let o = 33 + n + pad;
    r[o..o + 4].copy_from_slice(&0x0001_0002u32.to_be_bytes());
    r[o + 4..o + 6].copy_from_slice(&attrs.to_be_bytes());
    r[o + 8] = number;
    r
}

fn dir_records(d: &Dir, dirs: &[Dir], sizes: &[u32], files: &[u32]) -> Vec<Vec<u8>> {
    let size = sizes[dirs.iter().position(|x| std::ptr::eq(x, d)).unwrap_or(0)];
    let parent = &dirs[d.parent];
    let mut out = vec![
        record(&[0], d.block, size * 2048, [0, 0], 0x8000 | 0x0055, 0),
        record(&[1], parent.block, 0, [0, 0], 0x8000 | 0x0055, 0),
    ];
    let mut fi = 0;
    for k in &d.kids {
        match k {
            Kid::File {
                name,
                data,
                gap,
                number,
                ..
            } => {
                let block = files[fi];
                fi += 1;
                let il = if *gap == 0 { [0, 0] } else { [1, *gap] };
                out.push(record(
                    name.as_bytes(),
                    block,
                    data.len() as u32,
                    il,
                    0x0055,
                    *number,
                ));
            }
            Kid::Dir(i) => {
                out.push(record(
                    dirs[*i].name.as_bytes(),
                    dirs[*i].block,
                    sizes[*i] * 2048,
                    [0, 0],
                    0x8000 | 0x0055,
                    0,
                ));
            }
        }
    }
    out
}

fn pack(records: &[Vec<u8>]) -> Vec<Vec<u8>> {
    let mut blocks = vec![vec![0u8; 2048]];
    let mut at = 0;
    for r in records {
        if at + r.len() > 2048 {
            blocks.push(vec![0u8; 2048]);
            at = 0;
        }
        let b = blocks.last_mut().expect("a block");
        b[at..at + r.len()].copy_from_slice(r);
        at += r.len();
    }
    blocks
}

fn text(b: &mut [u8], s: &str) {
    b.fill(b' ');
    let n = s.len().min(b.len());
    b[..n].copy_from_slice(&s.as_bytes()[..n]);
}

/// The 2048-byte disc label record for `spec` with the given volume size,
/// path table size and block.
#[must_use]
pub fn label_record(spec: &Spec, volume_blocks: u32, pt_size: u32, pt_block: u32) -> Vec<u8> {
    let mut b = vec![0u8; 2048];
    b[0] = 1;
    b[1..6].copy_from_slice(b"CD-I ");
    b[6] = 1;
    text(&mut b[8..40], "CD-RTOS");
    text(&mut b[40..72], &spec.volume_id);
    b[84..88].copy_from_slice(&volume_blocks.to_be_bytes());
    b[122..124].copy_from_slice(&1u16.to_be_bytes());
    b[126..128].copy_from_slice(&1u16.to_be_bytes());
    b[130..132].copy_from_slice(&2048u16.to_be_bytes());
    b[136..140].copy_from_slice(&pt_size.to_be_bytes());
    b[148..152].copy_from_slice(&pt_block.to_be_bytes());
    text(&mut b[190..318], "ALBUM");
    text(&mut b[318..446], "PUBLISHER");
    text(&mut b[446..574], "PREPARER");
    text(&mut b[574..702], &spec.application);
    text(&mut b[702..734], "");
    text(&mut b[739..771], "");
    text(&mut b[776..808], "");
    b[813..829].copy_from_slice(b"1994010100000000");
    b[881] = 1;
    b
}

/// The terminator record.
#[must_use]
pub fn terminator_record() -> Vec<u8> {
    let mut b = vec![0u8; 2048];
    b[0] = 255;
    b[1..6].copy_from_slice(b"CD-I ");
    b[6] = 1;
    b
}

fn filler(file: u8) -> Blk {
    Blk {
        data: vec![0xEE; 2048],
        file,
        form2: false,
    }
}

fn wrap(blocks: &[Blk], layout: SectorLayout, label_end: usize) -> Vec<u8> {
    let mut out = Vec::new();
    for (n, b) in blocks.iter().enumerate() {
        let mut submode = SUBMODE_DATA;
        if n >= 16 && n <= label_end {
            submode |= SUBMODE_EOR;
            if n == label_end {
                submode |= SUBMODE_EOF;
            }
        }
        if b.form2 {
            submode |= SUBMODE_FORM2;
        }
        let sh = Subheader::new(b.file, 0, submode, 0);
        if layout == SectorLayout::Cooked2048 {
            out.extend_from_slice(&b.data);
            continue;
        }
        let raw = if b.form2 {
            let mut r = [0u8; RAW_SECTOR_SIZE];
            r[..12].copy_from_slice(&SYNC_PATTERN);
            let msf = lba_to_msf(n as i32)
                .expect("an address")
                .to_bcd()
                .expect("BCD");
            r[12..15].copy_from_slice(&msf);
            r[15] = 2;
            r[16..24].copy_from_slice(&sh.to_bytes());
            let take = b.data.len().min(FORM2_PAYLOAD_SIZE);
            r[24..24 + take].copy_from_slice(&b.data[..take]);
            regenerate_mode2_form2_edc(&mut r);
            r
        } else {
            let data: &[u8; COOKED_SECTOR_SIZE] = b.data[..].try_into().expect("2048 bytes");
            build_mode2_form1_sector(n as u32, data, sh).expect("a sector")
        };
        match layout {
            SectorLayout::Raw2352 => out.extend_from_slice(&raw),
            SectorLayout::Stripped2336 => out.extend_from_slice(&raw[16..]),
            SectorLayout::Cooked2048 => {}
        }
    }
    out
}

/// Build the image of `spec`. Block 16 holds the label, 17 the
/// terminator, 18 the path table.
#[must_use]
pub fn image(spec: &Spec) -> Vec<u8> {
    let mut dirs = Vec::new();
    let mut number = 0;
    plan(&spec.root, 0, "\0", &mut dirs, &mut number);
    let mut order = vec![0usize];
    let mut i = 0;
    while i < order.len() {
        for k in &dirs[order[i]].kids {
            if let Kid::Dir(c) = k {
                order.push(*c);
            }
        }
        i += 1;
    }
    let mut pt = Vec::new();
    for &d in &order {
        let nm: &[u8] = if d == 0 {
            &[0]
        } else {
            dirs[d].name.as_bytes()
        };
        let parent = if d == 0 {
            1
        } else {
            order
                .iter()
                .position(|&x| x == dirs[d].parent)
                .expect("a parent")
                + 1
        };
        pt.push((nm.len() as u8, 0u8, parent as u16, nm.to_vec(), d));
    }
    let pt_size: usize = pt.iter().map(|e| 8 + e.3.len() + (e.3.len() & 1)).sum();
    let pt_blocks = pt_size.div_ceil(2048).max(1) as u32;
    let mut next = 18 + pt_blocks;
    let mut sizes = vec![1u32; dirs.len()];
    for d in 0..dirs.len() {
        let mut probe_sizes = sizes.clone();
        let files = vec![0u32; dirs[d].kids.len()];
        let recs = dir_records(&dirs[d], &dirs, &probe_sizes, &files);
        probe_sizes[d] = pack(&recs).len() as u32;
        sizes[d] = probe_sizes[d];
    }
    for &d in &order {
        dirs[d].block = next;
        next += sizes[d];
    }
    let mut file_blocks = vec![Vec::new(); dirs.len()];
    let mut data_start = next;
    for &d in &order {
        for k in &dirs[d].kids {
            if let Kid::File { data, gap, .. } = k {
                let n = data.len().div_ceil(2048).max(1) as u32;
                file_blocks[d].push(data_start);
                data_start += n + u32::from(*gap) * n;
            }
        }
    }
    let total = data_start;
    let mut blocks: Vec<Blk> = Vec::new();
    let plain = |data: Vec<u8>| Blk {
        data,
        file: 0,
        form2: false,
    };
    for _ in 0..16 {
        blocks.push(plain(vec![0; 2048]));
    }
    blocks.push(plain(label_record(spec, total, pt_size as u32, 18)));
    blocks.push(plain(terminator_record()));
    let mut ptb = vec![0u8; pt_blocks as usize * 2048];
    let mut at = 0;
    for (len, xa, parent, nm, d) in &pt {
        ptb[at] = *len;
        ptb[at + 1] = *xa;
        ptb[at + 2..at + 6].copy_from_slice(&dirs[*d].block.to_be_bytes());
        ptb[at + 6..at + 8].copy_from_slice(&parent.to_be_bytes());
        ptb[at + 8..at + 8 + nm.len()].copy_from_slice(nm);
        at += 8 + nm.len() + (nm.len() & 1);
    }
    for c in ptb.chunks(2048) {
        blocks.push(plain(c.to_vec()));
    }

    for &d in &order {
        let recs = dir_records(&dirs[d], &dirs, &sizes, &file_blocks[d]);
        for b in pack(&recs) {
            blocks.push(plain(b));
        }
    }
    for &d in &order {
        for k in &dirs[d].kids {
            if let Kid::File {
                data,
                form2,
                gap,
                number,
                ..
            } = k
            {
                let mut chunks: Vec<&[u8]> = data.chunks(2048).collect();
                if chunks.is_empty() {
                    chunks.push(&[]);
                }
                for c in chunks {
                    let mut b = vec![0u8; 2048];
                    b[..c.len()].copy_from_slice(c);
                    blocks.push(Blk {
                        data: b,
                        file: *number,
                        form2: *form2,
                    });
                    for _ in 0..*gap {
                        blocks.push(filler(0xFF));
                    }
                }
            }
        }
    }
    wrap(&blocks, spec.layout, 17)
}

/// The fields of a synthetic module.
pub struct ModuleSpec {
    /// The type.
    pub kind: ModuleType,
    /// The name.
    pub name: String,
    /// The code or data after the name.
    pub body: Vec<u8>,
    /// Attribute byte.
    pub attr: u8,
    /// Revision level.
    pub rev: u8,
    /// Edition.
    pub edition: u16,
    /// Memory size.
    pub mem: u32,
    /// Stack size.
    pub stack: u32,
}

impl Default for ModuleSpec {
    fn default() -> Self {
        Self {
            kind: ModuleType::Program,
            name: "prog".to_owned(),
            body: vec![0x4E, 0x71],
            attr: 0x80,
            rev: 1,
            edition: 3,
            mem: 1024,
            stack: 256,
        }
    }
}

/// One module: header, name with the last character's high bit set, body,
/// computed parity and CRC.
#[must_use]
pub fn module(spec: &ModuleSpec) -> Vec<u8> {
    let hl = match spec.kind {
        ModuleType::System | ModuleType::FileManager => 56,
        ModuleType::Driver => 60,
        ModuleType::Program => 72,
        ModuleType::TrapLib => 80,
        _ => HEADER_LEN,
    };
    let mut name = spec.name.as_bytes().to_vec();
    if let Some(l) = name.last_mut() {
        *l |= 0x80;
    }
    let size = hl + name.len() + spec.body.len() + 3;
    let mut m = vec![0u8; size];
    m[0..2].copy_from_slice(&0x4AFCu16.to_be_bytes());
    m[2..4].copy_from_slice(&1u16.to_be_bytes());
    m[4..8].copy_from_slice(&(size as u32).to_be_bytes());
    m[8..12].copy_from_slice(&0x0001_0002u32.to_be_bytes());
    m[12..16].copy_from_slice(&(hl as u32).to_be_bytes());
    m[16..18].copy_from_slice(&0x0555u16.to_be_bytes());
    m[18] = spec.kind.code();
    m[19] = 1;
    m[20] = spec.attr;
    m[21] = spec.rev;
    m[22..24].copy_from_slice(&spec.edition.to_be_bytes());
    if hl >= 56 {
        m[48..52].copy_from_slice(&((hl + name.len()) as u32).to_be_bytes());
    }
    if hl >= 60 {
        m[56..60].copy_from_slice(&spec.mem.to_be_bytes());
    }
    if hl >= 72 {
        m[60..64].copy_from_slice(&spec.stack.to_be_bytes());
    }
    m[hl..hl + name.len()].copy_from_slice(&name);
    m[hl + name.len()..size - 3].copy_from_slice(&spec.body);
    let p = header_parity(&m);
    m[46..48].copy_from_slice(&p.to_be_bytes());
    let c = crc24(&m[..size - 3]);
    m[size - 3..].copy_from_slice(&c.to_be_bytes()[1..]);
    m
}
