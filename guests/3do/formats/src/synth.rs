//! Synthetic Opera images for tests: a tree of files and directories laid
//! out into 2048-byte blocks, optionally wrapped into raw Mode 1 sectors.

use crate::image::{BLOCK, RAW_PREFIX, RAW_SECTOR, SYNC};

/// A node of the synthetic tree.
pub enum Node {
    /// A file with its bytes.
    File(String, Vec<u8>),
    /// A directory with children.
    Dir(String, Vec<Node>),
}

/// The parameters of an image.
pub struct Spec {
    /// The volume name.
    pub name: String,
    /// The root's children.
    pub root: Vec<Node>,
    /// The most entry bytes per directory block (small forces chains).
    pub dir_block_budget: usize,
    /// Wrap into raw 2352-byte sectors.
    pub raw: bool,
}

impl Default for Spec {
    fn default() -> Self {
        Self {
            name: "VOL".to_owned(),
            root: Vec::new(),
            dir_block_budget: BLOCK,
            raw: false,
        }
    }
}

fn put(b: &mut [u8], at: usize, v: u32) {
    b[at..at + 4].copy_from_slice(&v.to_be_bytes());
}

fn name32(b: &mut [u8], at: usize, s: &str) {
    b[at..at + s.len().min(31)].copy_from_slice(&s.as_bytes()[..s.len().min(31)]);
}

struct Ent {
    flags: u32,
    id: u32,
    ty: [u8; 4],
    bytes: u32,
    blocks: u32,
    name: String,
    start: u32,
}

fn dir_blocks(n: usize, budget: usize) -> Vec<Vec<usize>> {
    let each = 72;
    let per = ((budget.min(BLOCK) - 20) / each).max(1);
    (0..n)
        .collect::<Vec<_>>()
        .chunks(per)
        .map(<[usize]>::to_vec)
        .collect()
}

fn lay(nodes: &[Node], spec: &Spec, img: &mut Vec<Vec<u8>>, ids: &mut u32) -> (u32, u32) {
    let mut ents: Vec<Ent> = Vec::new();
    for n in nodes {
        *ids += 1;
        match n {
            Node::File(name, data) => {
                let start = img.len() as u32;
                for c in data.chunks(BLOCK) {
                    let mut b = vec![0u8; BLOCK];
                    b[..c.len()].copy_from_slice(c);
                    img.push(b);
                }
                ents.push(Ent {
                    flags: 2,
                    id: *ids,
                    ty: *b"data",
                    bytes: data.len() as u32,
                    blocks: data.len().div_ceil(BLOCK) as u32,
                    name: name.clone(),
                    start,
                });
            }
            Node::Dir(name, kids) => {
                let (start, blocks) = lay(kids, spec, img, ids);
                ents.push(Ent {
                    flags: 7,
                    id: *ids,
                    ty: *b"\0\0\0\0",
                    bytes: blocks * BLOCK as u32,
                    blocks,
                    name: name.clone(),
                    start,
                });
            }
        }
    }
    let groups = dir_blocks(ents.len().max(1), spec.dir_block_budget);
    let start = img.len() as u32;
    let count = groups.len() as u32;
    for (gi, g) in groups.iter().enumerate() {
        let mut b = vec![0u8; BLOCK];
        let next = if gi + 1 < groups.len() {
            gi as u32 + 1
        } else {
            u32::MAX
        };
        put(&mut b, 0, next);
        put(&mut b, 4, if gi == 0 { u32::MAX } else { gi as u32 - 1 });
        let mut at = 20;
        for (k, &i) in g.iter().enumerate() {
            if ents.is_empty() {
                break;
            }
            let e = &ents[i];
            let mut flags = e.flags;
            if k + 1 == g.len() {
                flags |= 0x8000_0000;
                if gi + 1 == groups.len() {
                    flags |= 0x4000_0000;
                }
            }
            put(&mut b, at, flags);
            put(&mut b, at + 4, e.id);
            b[at + 8..at + 12].copy_from_slice(&e.ty);
            put(&mut b, at + 12, BLOCK as u32);
            put(&mut b, at + 16, e.bytes);
            put(&mut b, at + 20, e.blocks);
            put(&mut b, at + 24, 1);
            put(&mut b, at + 28, 0);
            name32(&mut b, at + 32, &e.name);
            put(&mut b, at + 64, 0);
            put(&mut b, at + 68, e.start);
            at += 72;
        }
        put(&mut b, 12, at as u32);
        put(&mut b, 16, 20);
        img.push(b);
    }
    (start, count)
}

/// Build the image bytes of `spec`.
#[must_use]
pub fn image(spec: &Spec) -> Vec<u8> {
    let mut blocks = vec![vec![0u8; BLOCK]];
    let mut ids = 0;
    let (root, root_blocks) = lay(&spec.root, spec, &mut blocks, &mut ids);
    let l = &mut blocks[0];
    l[0] = 1;
    l[1..6].fill(0x5A);
    l[6] = 1;
    name32(l, 8, "synthetic");
    name32(l, 40, &spec.name);
    put(l, 72, 7);
    put(l, 76, BLOCK as u32);
    let total = blocks.len() as u32;
    put(&mut blocks[0], 80, total);
    let l = &mut blocks[0];
    put(l, 84, 0x100);
    put(l, 88, root_blocks);
    put(l, 92, BLOCK as u32);
    put(l, 96, 0);
    put(l, 100, root);
    if !spec.raw {
        return blocks.concat();
    }
    let mut out = Vec::new();
    for b in &blocks {
        let mut s = vec![0u8; RAW_SECTOR];
        s[..12].copy_from_slice(&SYNC);
        s[15] = 1;
        s[RAW_PREFIX..RAW_PREFIX + BLOCK].copy_from_slice(b);
        out.extend_from_slice(&s);
    }
    out
}

/// Build a valid AIF file: header, then `body` padded to words; the entry
/// `BL` targets `entry_offset` words past the instruction's own address + 8.
#[must_use]
pub fn aif(image_base: u32, entry_offset: i32, body: &[u8], big: bool) -> Vec<u8> {
    let nop = 0xE1A0_0000u32;
    let mut body = body.to_vec();
    while !body.len().is_multiple_of(4) {
        body.push(0);
    }
    let size = (128 + body.len()) as u32;
    let words = [
        nop,
        nop,
        nop,
        0xEB00_0000 | (entry_offset as u32 & 0x00FF_FFFF),
        0xEF00_0011,
        size,
        0,
        0,
        0x40,
        0,
        image_base,
        0,
        32,
        0,
        0,
        0,
    ];
    let mut out = Vec::new();
    for w in words {
        out.extend_from_slice(&if big {
            w.to_be_bytes()
        } else {
            w.to_le_bytes()
        });
    }
    out.resize(128, 0);
    out.extend_from_slice(&body);
    out
}
