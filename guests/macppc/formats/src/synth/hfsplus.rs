//! Synthetic HFS+ and HFSX volumes, laid out from TN1150's facts: a volume
//! header and its alternate copy, the allocation bitmap, catalog, extents
//! overflow and attributes B-trees, file forks cut into extents on request,
//! hard links in the metadata directory, a journal info block and an empty
//! journal, and an HFS wrapper. Contents are counting patterns or test
//! strings.

use std::cmp::Ordering;

use crate::hfsplus::btree::{BIG_KEYS, VARIABLE_INDEX_KEYS};
use crate::hfsplus::catalog::{
    ATTRIBUTES_FILE_ID, CATALOG_FILE_ID, EXTENTS_FILE_ID, FILE_RECORD, FILE_THREAD_RECORD,
    FIRST_USER_ID, FOLDER_RECORD, FOLDER_THREAD_RECORD, HARD_LINK_TYPE, HFS_PLUS_CREATOR,
    ROOT_FOLDER_ID, ROOT_PARENT_ID,
};
use crate::hfsplus::fork::{Extent, ForkType};
use crate::hfsplus::journal::{ENDIAN_MAGIC, JOURNAL_HEADER_MAGIC, JOURNAL_IN_FS};
use crate::hfsplus::unicode::{CASE_FOLDING, NameOrder};
use crate::hfsplus::{
    ATTR_JOURNALED, ATTR_UNMOUNTED, Flavor, HEADER_OFFSET, INODE_PREFIX, METADATA_FOLDER,
    SIGNATURE_HFS, SIGNATURE_HFS_PLUS, SIGNATURE_HFSX, VERSION_HFS_PLUS, VERSION_HFSX,
};

/// An item of a synthetic volume's tree.
#[derive(Debug, Clone)]
pub enum Item {
    /// A folder and its contents.
    Folder {
        /// Its name.
        name: String,
        /// Its contents.
        children: Vec<Item>,
    },
    /// A file.
    File {
        /// Its name.
        name: String,
        /// The data fork.
        data: Vec<u8>,
        /// The resource fork.
        rsrc: Vec<u8>,
        /// Allocation blocks per extent, with a free block between extents;
        /// 0 for one extent per fork.
        chunk: u32,
    },
    /// A hard link file to indirect node `iNode<n>`.
    Link {
        /// Its name.
        name: String,
        /// The link reference.
        inode: u32,
    },
}

impl Item {
    /// A folder.
    pub fn folder(name: &str, children: Vec<Item>) -> Item {
        Item::Folder {
            name: name.into(),
            children,
        }
    }

    /// A file with a data fork only, in one extent.
    pub fn file(name: &str, data: &[u8]) -> Item {
        Item::File {
            name: name.into(),
            data: data.to_vec(),
            rsrc: Vec::new(),
            chunk: 0,
        }
    }

    /// A file with both forks, each cut into extents of `chunk` blocks.
    pub fn forks(name: &str, data: Vec<u8>, rsrc: Vec<u8>, chunk: u32) -> Item {
        Item::File {
            name: name.into(),
            data,
            rsrc,
            chunk,
        }
    }

    /// A hard link to `iNode<inode>`.
    pub fn link(name: &str, inode: u32) -> Item {
        Item::Link {
            name: name.into(),
            inode,
        }
    }
}

/// `count` bytes of a counting pattern seeded by `seed`.
pub fn pattern(count: usize, seed: u8) -> Vec<u8> {
    (0..count)
        .map(|i| ((i % 251) as u8).wrapping_add(seed))
        .collect()
}

/// A synthetic volume.
#[derive(Debug, Clone)]
pub struct Image {
    /// HFS+ or HFSX.
    pub flavor: Flavor,
    /// The catalog's `keyCompareType` on HFSX.
    pub key_compare: u8,
    /// `blockSize`.
    pub block_size: u32,
    /// The B-tree node size.
    pub node_size: u16,
    /// The volume name.
    pub name: String,
    /// The root folder's contents.
    pub root: Vec<Item>,
    /// Indirect node files `(link reference, data)` in the metadata
    /// directory.
    pub inodes: Vec<(u32, Vec<u8>)>,
    /// Give the volume a journal.
    pub journal: bool,
    /// Inline attributes `(catalog id, name, data)`.
    pub attributes: Vec<(u32, String, Vec<u8>)>,
    /// Cut the catalog file into extents of this many blocks; 0 for one.
    pub catalog_chunk: u32,
}

impl Image {
    /// An empty HFS+ volume named `name` with 512-byte blocks and nodes.
    pub fn new(name: &str) -> Image {
        Image {
            flavor: Flavor::HfsPlus,
            key_compare: CASE_FOLDING,
            block_size: 512,
            node_size: 512,
            name: name.into(),
            root: Vec::new(),
            inodes: Vec::new(),
            journal: false,
            attributes: Vec::new(),
            catalog_chunk: 0,
        }
    }

    fn order(&self) -> NameOrder {
        match (self.flavor, self.key_compare) {
            (Flavor::Hfsx, crate::hfsplus::unicode::BINARY_COMPARE) => NameOrder::Binary,
            _ => NameOrder::CaseFolding,
        }
    }

    /// The volume's bytes.
    pub fn bytes(&self) -> Vec<u8> {
        build(self)
    }
}

fn put16(v: &mut Vec<u8>, x: u16) {
    v.extend_from_slice(&x.to_be_bytes());
}

fn put32(v: &mut Vec<u8>, x: u32) {
    v.extend_from_slice(&x.to_be_bytes());
}

fn set32(v: &mut [u8], at: usize, x: u32) {
    v[at..at + 4].copy_from_slice(&x.to_be_bytes());
}

fn set16(v: &mut [u8], at: usize, x: u16) {
    v[at..at + 2].copy_from_slice(&x.to_be_bytes());
}

fn utf16(s: &str) -> Vec<u16> {
    s.encode_utf16().collect()
}

fn uni(v: &mut Vec<u8>, name: &[u16]) {
    put16(v, name.len() as u16);
    for &c in name {
        put16(v, c);
    }
}

#[derive(Debug, Clone, Default)]
struct Fork {
    len: u64,
    blocks: u32,
    extents: Vec<Extent>,
}

fn fork_bytes(f: &Fork) -> Vec<u8> {
    let mut v = Vec::with_capacity(80);
    put32(&mut v, (f.len >> 32) as u32);
    put32(&mut v, f.len as u32);
    put32(&mut v, 0);
    put32(&mut v, f.blocks);
    for i in 0..8 {
        let e = f.extents.get(i).copied().unwrap_or_default();
        put32(&mut v, e.start_block);
        put32(&mut v, e.block_count);
    }
    v
}

enum Kind {
    Folder {
        valence: u32,
    },
    File {
        data: usize,
        rsrc: usize,
        chunk: u32,
        link: Option<u32>,
        nlink: u32,
    },
}

struct Node {
    id: u32,
    parent: u32,
    name: Vec<u16>,
    kind: Kind,
}

struct Plan {
    nodes: Vec<Node>,
    contents: Vec<Vec<u8>>,
    next_id: u32,
}

impl Plan {
    fn add(&mut self, parent: u32, items: &[Item]) {
        for it in items {
            let id = self.next_id;
            self.next_id += 1;
            match it {
                Item::Folder { name, children } => {
                    self.nodes.push(Node {
                        id,
                        parent,
                        name: utf16(name),
                        kind: Kind::Folder {
                            valence: children.len() as u32,
                        },
                    });
                    self.add(id, children);
                }
                Item::File {
                    name,
                    data,
                    rsrc,
                    chunk,
                } => {
                    self.contents.push(data.clone());
                    self.contents.push(rsrc.clone());
                    self.nodes.push(Node {
                        id,
                        parent,
                        name: utf16(name),
                        kind: Kind::File {
                            data: self.contents.len() - 2,
                            rsrc: self.contents.len() - 1,
                            chunk: *chunk,
                            link: None,
                            nlink: 1,
                        },
                    });
                }
                Item::Link { name, inode } => {
                    self.contents.push(Vec::new());
                    self.nodes.push(Node {
                        id,
                        parent,
                        name: utf16(name),
                        kind: Kind::File {
                            data: self.contents.len() - 1,
                            rsrc: self.contents.len() - 1,
                            chunk: 0,
                            link: Some(*inode),
                            nlink: 1,
                        },
                    });
                }
            }
        }
    }
}

struct Alloc {
    bs: u64,
    next: u32,
    overflow: Vec<(u32, u8, u32, Vec<Extent>)>,
}

impl Alloc {
    fn fork(&mut self, id: u32, fork: ForkType, len: u64, chunk: u32) -> Fork {
        let blocks = len.div_ceil(self.bs) as u32;
        let mut extents = Vec::new();
        let mut left = blocks;
        while left > 0 {
            let n = if chunk == 0 { left } else { chunk.min(left) };
            extents.push(Extent {
                start_block: self.next,
                block_count: n,
            });
            self.next += n + u32::from(chunk != 0);
            left -= n;
        }
        if extents.len() > 8 {
            let mut done: u32 = extents[..8].iter().map(|e| e.block_count).sum();
            for group in extents[8..].chunks(8) {
                self.overflow.push((id, fork.byte(), done, group.to_vec()));
                done += group.iter().map(|e| e.block_count).sum::<u32>();
            }
        }
        Fork {
            len,
            blocks,
            extents,
        }
    }
}

struct Tree {
    node_size: usize,
    max_key: u16,
    attributes: u32,
    compare_type: u8,
}

fn node_bytes(
    ns: usize,
    kind: i8,
    height: u8,
    f_link: u32,
    b_link: u32,
    recs: &[Vec<u8>],
) -> Vec<u8> {
    let mut n = vec![0u8; ns];
    set32(&mut n, 0, f_link);
    set32(&mut n, 4, b_link);
    n[8] = kind as u8;
    n[9] = height;
    set16(&mut n, 10, recs.len() as u16);
    let mut at = 14;
    for (i, r) in recs.iter().enumerate() {
        set16(&mut n, ns - 2 * (i + 1), at as u16);
        n[at..at + r.len()].copy_from_slice(r);
        at += r.len();
    }
    set16(&mut n, ns - 2 * (recs.len() + 1), at as u16);
    n
}

fn fits(ns: usize, recs: &[Vec<u8>], extra: &[u8]) -> bool {
    let used: usize = recs.iter().map(Vec::len).sum::<usize>() + extra.len();
    14 + used + 2 * (recs.len() + 2) <= ns
}

fn pack(ns: usize, recs: Vec<Vec<u8>>) -> Vec<Vec<Vec<u8>>> {
    let mut out: Vec<Vec<Vec<u8>>> = Vec::new();
    let mut cur: Vec<Vec<u8>> = Vec::new();
    for r in recs {
        if !cur.is_empty() && !fits(ns, &cur, &r) {
            out.push(std::mem::take(&mut cur));
        }
        assert!(fits(ns, &cur, &r), "a B-tree record fits a node");
        cur.push(r);
    }
    if !cur.is_empty() {
        out.push(cur);
    }
    out
}

fn key_of(r: &[u8]) -> &[u8] {
    let len = usize::from(u16::from_be_bytes([r[0], r[1]]));
    &r[..len + 2]
}

impl Tree {
    fn nodes_for(&self, recs: &[Vec<u8>]) -> usize {
        self.bytes(recs.to_vec(), 0).len() / self.node_size
    }

    fn bytes(&self, recs: Vec<Vec<u8>>, min_nodes: usize) -> Vec<u8> {
        let ns = self.node_size;
        let count = recs.len() as u32;
        let leaves = pack(ns, recs);
        let mut levels: Vec<Vec<Vec<Vec<u8>>>> = vec![leaves];
        while levels.last().is_some_and(|l| l.len() > 1) {
            let below = levels.last().expect("a level");
            let base = 1 + levels.iter().map(Vec::len).sum::<usize>() - below.len();
            let mut idx = Vec::new();
            for (i, n) in below.iter().enumerate() {
                let mut k = key_of(&n[0]).to_vec();
                if self.attributes & VARIABLE_INDEX_KEYS == 0 {
                    k.resize(usize::from(self.max_key) + 2, 0);
                    set16(&mut k, 0, self.max_key);
                }
                put32(&mut k, (base + i) as u32);
                idx.push(k);
            }
            levels.push(pack(ns, idx));
        }
        let used: usize = 1 + levels.iter().map(Vec::len).sum::<usize>();
        let total = used.max(min_nodes);
        let mut out = vec![0u8; total * ns];
        let leaf_count = levels[0].len();
        let depth = if count == 0 { 0 } else { levels.len() };
        let root = if count == 0 { 0 } else { used - 1 };
        let mut number = 1usize;
        for (lv, nodes) in levels.iter().enumerate() {
            let first = number;
            for (i, recs) in nodes.iter().enumerate() {
                let f = if i + 1 < nodes.len() {
                    first + i + 1
                } else {
                    0
                };
                let b = if i > 0 { first + i - 1 } else { 0 };
                let kind = if lv == 0 { -1 } else { 0 };
                let n = node_bytes(ns, kind, (lv + 1) as u8, f as u32, b as u32, recs);
                out[number * ns..(number + 1) * ns].copy_from_slice(&n);
                number += 1;
            }
        }
        let mut h = Vec::new();
        put16(&mut h, depth as u16);
        put32(&mut h, root as u32);
        put32(&mut h, count);
        put32(&mut h, if count == 0 { 0 } else { 1 });
        put32(&mut h, if count == 0 { 0 } else { leaf_count as u32 });
        put16(&mut h, ns as u16);
        put16(&mut h, self.max_key);
        put32(&mut h, total as u32);
        put32(&mut h, (total - used) as u32);
        put16(&mut h, 0);
        put32(&mut h, ns as u32);
        h.push(0);
        h.push(self.compare_type);
        put32(&mut h, self.attributes);
        h.resize(106, 0);
        let user = vec![0u8; 128];
        let map_len = ns - 14 - 106 - 128 - 8;
        let mut map = vec![0u8; map_len];
        for i in 0..used.min(map_len * 8) {
            map[i / 8] |= 0x80 >> (i % 8);
        }
        let hn = node_bytes(ns, 1, 0, 0, 0, &[h, user, map]);
        out[..ns].copy_from_slice(&hn);
        out
    }
}

fn catalog_key(parent: u32, name: &[u16]) -> Vec<u8> {
    let mut k = Vec::new();
    put16(&mut k, (6 + 2 * name.len()) as u16);
    put32(&mut k, parent);
    uni(&mut k, name);
    k
}

fn bsd(v: &mut Vec<u8>, mode: u16, special: u32) {
    put32(v, 0);
    put32(v, 0);
    v.push(0);
    v.push(0);
    put16(v, mode);
    put32(v, special);
}

fn folder_record(id: u32, valence: u32) -> Vec<u8> {
    let mut v = Vec::new();
    put16(&mut v, FOLDER_RECORD);
    put16(&mut v, 0);
    put32(&mut v, valence);
    put32(&mut v, id);
    for _ in 0..5 {
        put32(&mut v, 0x7C00_0000);
    }
    bsd(&mut v, 0o040755, 0);
    v.resize(88, 0);
    v
}

fn file_record(id: u32, link: Option<u32>, nlink: u32, data: &Fork, rsrc: &Fork) -> Vec<u8> {
    let mut v = Vec::new();
    put16(&mut v, FILE_RECORD);
    put16(&mut v, 0);
    put32(&mut v, 0);
    put32(&mut v, id);
    for _ in 0..5 {
        put32(&mut v, 0x7C00_0000);
    }
    match link {
        Some(r) => bsd(&mut v, 0o100644, r),
        None => bsd(&mut v, 0o100644, nlink),
    }
    match link {
        Some(_) => {
            v.extend_from_slice(&HARD_LINK_TYPE);
            v.extend_from_slice(&HFS_PLUS_CREATOR);
            put16(&mut v, 0x0100);
        }
        None => {
            v.extend_from_slice(b"TEXT");
            v.extend_from_slice(b"rlft");
            put16(&mut v, 0);
        }
    }
    v.resize(88, 0);
    v.extend(fork_bytes(data));
    v.extend(fork_bytes(rsrc));
    v
}

fn thread_record(t: u16, parent: u32, name: &[u16]) -> Vec<u8> {
    let mut v = Vec::new();
    put16(&mut v, t);
    put16(&mut v, 0);
    put32(&mut v, parent);
    uni(&mut v, name);
    v
}

fn leaf(key: Vec<u8>, data: Vec<u8>) -> Vec<u8> {
    let mut r = key;
    if r.len() % 2 == 1 {
        r.push(0);
    }
    r.extend(data);
    r
}

struct Built {
    recs: Vec<(u32, Vec<u16>, Vec<u8>)>,
}

fn catalog_records(plan: &Plan, forks: &[(Fork, Fork)], order: NameOrder) -> Vec<Vec<u8>> {
    let mut b = Built { recs: Vec::new() };
    for (i, n) in plan.nodes.iter().enumerate() {
        let (rec, thread) = match &n.kind {
            Kind::Folder { valence } => (folder_record(n.id, *valence), FOLDER_THREAD_RECORD),
            Kind::File { link, nlink, .. } => {
                let (d, r) = &forks[i];
                (file_record(n.id, *link, *nlink, d, r), FILE_THREAD_RECORD)
            }
        };
        b.recs.push((n.parent, n.name.clone(), rec));
        b.recs
            .push((n.id, Vec::new(), thread_record(thread, n.parent, &n.name)));
    }
    b.recs.sort_by(|a, c| {
        a.0.cmp(&c.0)
            .then_with(|| order.compare(&a.1, &c.1))
            .then(Ordering::Equal)
    });
    b.recs
        .into_iter()
        .map(|(p, name, d)| leaf(catalog_key(p, &name), d))
        .collect()
}

fn extent_records(ov: &[(u32, u8, u32, Vec<Extent>)]) -> Vec<Vec<u8>> {
    let mut v: Vec<_> = ov.to_vec();
    v.sort_by_key(|&(id, fork, start, _)| (id, fork, start));
    v.into_iter()
        .map(|(id, fork, start, ext)| {
            let mut r = Vec::new();
            put16(&mut r, 10);
            r.push(fork);
            r.push(0);
            put32(&mut r, id);
            put32(&mut r, start);
            for i in 0..8 {
                let e = ext.get(i).copied().unwrap_or_default();
                put32(&mut r, e.start_block);
                put32(&mut r, e.block_count);
            }
            r
        })
        .collect()
}

fn attribute_records(attrs: &[(u32, String, Vec<u8>)]) -> Vec<Vec<u8>> {
    let mut v: Vec<_> = attrs
        .iter()
        .map(|(id, name, data)| (*id, utf16(name), data.clone()))
        .collect();
    v.sort_by(|a, b| a.0.cmp(&b.0).then_with(|| a.1.cmp(&b.1)));
    v.into_iter()
        .map(|(id, name, data)| {
            let mut k = Vec::new();
            put16(&mut k, (12 + 2 * name.len()) as u16);
            put16(&mut k, 0);
            put32(&mut k, id);
            put32(&mut k, 0);
            uni(&mut k, &name);
            let mut d = Vec::new();
            put32(&mut d, 0x10);
            put32(&mut d, 0);
            put32(&mut d, 0);
            put32(&mut d, data.len() as u32);
            d.extend(data);
            if d.len() % 2 == 1 {
                d.push(0);
            }
            leaf(k, d)
        })
        .collect()
}

fn build(img: &Image) -> Vec<u8> {
    let bs = img.block_size as usize;
    let ns = usize::from(img.node_size);
    let order = img.order();
    let mut plan = Plan {
        nodes: Vec::new(),
        contents: Vec::new(),
        next_id: FIRST_USER_ID,
    };
    plan.nodes.push(Node {
        id: ROOT_FOLDER_ID,
        parent: ROOT_PARENT_ID,
        name: utf16(&img.name),
        kind: Kind::Folder {
            valence: img.root.len() as u32,
        },
    });
    plan.add(ROOT_FOLDER_ID, &img.root);
    let links = plan
        .nodes
        .iter()
        .filter(|n| matches!(n.kind, Kind::File { link: Some(_), .. }))
        .count();
    if !img.inodes.is_empty() || links > 0 {
        let meta = plan.next_id;
        plan.next_id += 1;
        plan.nodes.push(Node {
            id: meta,
            parent: ROOT_FOLDER_ID,
            name: utf16(METADATA_FOLDER),
            kind: Kind::Folder {
                valence: img.inodes.len() as u32,
            },
        });
        for (r, data) in &img.inodes {
            let id = plan.next_id;
            plan.next_id += 1;
            let nlink = plan
                .nodes
                .iter()
                .filter(|n| matches!(n.kind, Kind::File { link: Some(x), .. } if x == *r))
                .count() as u32;
            plan.contents.push(data.clone());
            plan.contents.push(Vec::new());
            plan.nodes.push(Node {
                id,
                parent: meta,
                name: utf16(&format!("{INODE_PREFIX}{r}")),
                kind: Kind::File {
                    data: plan.contents.len() - 2,
                    rsrc: plan.contents.len() - 1,
                    chunk: 0,
                    link: None,
                    nlink,
                },
            });
        }
    }
    let ctype = match img.flavor {
        Flavor::HfsPlus => 0,
        Flavor::Hfsx => img.key_compare,
    };
    let cat = Tree {
        node_size: ns,
        max_key: 516,
        attributes: BIG_KEYS | VARIABLE_INDEX_KEYS,
        compare_type: ctype,
    };
    let ext = Tree {
        node_size: ns,
        max_key: 10,
        attributes: BIG_KEYS,
        compare_type: 0,
    };
    let att = Tree {
        node_size: ns,
        max_key: 266,
        attributes: BIG_KEYS | VARIABLE_INDEX_KEYS,
        compare_type: 0,
    };
    let empty = vec![(Fork::default(), Fork::default()); plan.nodes.len()];
    let cat_nodes = cat.nodes_for(&catalog_records(&plan, &empty, order));
    let cat_blocks = (cat_nodes * ns).div_ceil(bs) as u32;
    let mut sizing = Alloc {
        bs: bs as u64,
        next: 0,
        overflow: Vec::new(),
    };
    sizing.fork(
        CATALOG_FILE_ID,
        ForkType::Data,
        u64::from(cat_blocks) * bs as u64,
        img.catalog_chunk,
    );
    for n in &plan.nodes {
        if let Kind::File {
            data, rsrc, chunk, ..
        } = n.kind
        {
            sizing.fork(
                n.id,
                ForkType::Data,
                plan.contents[data].len() as u64,
                chunk,
            );
            sizing.fork(
                n.id,
                ForkType::Resource,
                plan.contents[rsrc].len() as u64,
                chunk,
            );
        }
    }
    let ext_nodes = ext.nodes_for(&extent_records(&sizing.overflow)).max(2);
    let ext_blocks = (ext_nodes * ns).div_ceil(bs) as u32;
    let att_recs = attribute_records(&img.attributes);
    let att_blocks = if att_recs.is_empty() {
        0
    } else {
        (att.nodes_for(&att_recs) * ns).div_ceil(bs) as u32
    };
    let journal_blocks = if img.journal {
        1 + (4096u32).div_ceil(img.block_size)
    } else {
        0
    };
    let reserved = (HEADER_OFFSET + 512).div_ceil(bs) as u32;
    let others = reserved + ext_blocks + att_blocks + journal_blocks + sizing.next + 2;
    let mut alloc_blocks = 1u32;
    loop {
        let total = others + alloc_blocks;
        let need = (total as usize).div_ceil(8).div_ceil(bs) as u32;
        if need <= alloc_blocks {
            break;
        }
        alloc_blocks = need;
    }
    let total_blocks = others + alloc_blocks;
    let mut a = Alloc {
        bs: bs as u64,
        next: reserved,
        overflow: Vec::new(),
    };
    let alloc_fork = a.fork(6, ForkType::Data, u64::from(alloc_blocks) * bs as u64, 0);
    let ext_fork = a.fork(
        EXTENTS_FILE_ID,
        ForkType::Data,
        u64::from(ext_blocks) * bs as u64,
        0,
    );
    let att_fork = a.fork(
        ATTRIBUTES_FILE_ID,
        ForkType::Data,
        u64::from(att_blocks) * bs as u64,
        0,
    );
    let (jib, jstart) = if img.journal {
        let j = a.next;
        a.next += journal_blocks;
        (j, j + 1)
    } else {
        (0, 0)
    };
    let cat_fork = a.fork(
        CATALOG_FILE_ID,
        ForkType::Data,
        u64::from(cat_blocks) * bs as u64,
        img.catalog_chunk,
    );
    let mut forks = Vec::with_capacity(plan.nodes.len());
    let mut writes = Vec::new();
    for n in &plan.nodes {
        if let Kind::File {
            data, rsrc, chunk, ..
        } = n.kind
        {
            let d = a.fork(
                n.id,
                ForkType::Data,
                plan.contents[data].len() as u64,
                chunk,
            );
            let r = a.fork(
                n.id,
                ForkType::Resource,
                plan.contents[rsrc].len() as u64,
                chunk,
            );
            writes.push((d.extents.clone(), data));
            writes.push((r.extents.clone(), rsrc));
            forks.push((d, r));
        } else {
            forks.push((Fork::default(), Fork::default()));
        }
    }
    assert!(
        a.next < total_blocks,
        "the synthetic volume fits its blocks"
    );
    let mut vol = vec![0u8; total_blocks as usize * bs];
    let write = |vol: &mut Vec<u8>, ext: &[Extent], bytes: &[u8]| {
        let mut at = 0;
        for e in ext {
            let len = (e.block_count as usize * bs).min(bytes.len() - at);
            let o = e.start_block as usize * bs;
            vol[o..o + len].copy_from_slice(&bytes[at..at + len]);
            at += len;
        }
    };
    for (ext_list, i) in &writes {
        write(&mut vol, ext_list, &plan.contents[*i]);
    }
    let cat_bytes = cat.bytes(
        catalog_records(&plan, &forks, order),
        cat_blocks as usize * bs / ns,
    );
    write(&mut vol, &cat_fork.extents, &cat_bytes);
    let ext_bytes = ext.bytes(extent_records(&a.overflow), ext_blocks as usize * bs / ns);
    write(&mut vol, &ext_fork.extents, &ext_bytes);
    if att_blocks > 0 {
        let att_bytes = att.bytes(att_recs, att_blocks as usize * bs / ns);
        write(&mut vol, &att_fork.extents, &att_bytes);
    }
    let alloc_end = alloc_fork.extents[0].start_block as usize * bs;
    for blk in 0..a.next.max(reserved) {
        vol[alloc_end + blk as usize / 8] |= 0x80 >> (blk % 8);
    }
    let last = total_blocks - 1;
    vol[alloc_end + last as usize / 8] |= 0x80 >> (last % 8);
    if img.journal {
        let j = jib as usize * bs;
        set32(&mut vol, j, JOURNAL_IN_FS);
        let joff = u64::from(jstart) * bs as u64;
        let jsize = u64::from(journal_blocks - 1) * bs as u64;
        set32(&mut vol, j + 36, (joff >> 32) as u32);
        set32(&mut vol, j + 40, joff as u32);
        set32(&mut vol, j + 44, (jsize >> 32) as u32);
        set32(&mut vol, j + 48, jsize as u32);
        let h = joff as usize;
        set32(&mut vol, h, JOURNAL_HEADER_MAGIC);
        set32(&mut vol, h + 4, ENDIAN_MAGIC);
        set32(&mut vol, h + 12, 512);
        set32(&mut vol, h + 20, 512);
        set32(&mut vol, h + 28, jsize as u32);
        set32(&mut vol, h + 32, 4096);
        set32(&mut vol, h + 40, 512);
    }
    let files = plan
        .nodes
        .iter()
        .filter(|n| matches!(n.kind, Kind::File { .. }))
        .count() as u32;
    let folders = plan.nodes.len() as u32 - files - 1;
    let mut h = Vec::with_capacity(512);
    let (sig, ver) = match img.flavor {
        Flavor::HfsPlus => (SIGNATURE_HFS_PLUS, VERSION_HFS_PLUS),
        Flavor::Hfsx => (SIGNATURE_HFSX, VERSION_HFSX),
    };
    put16(&mut h, sig);
    put16(&mut h, ver);
    put32(
        &mut h,
        ATTR_UNMOUNTED | if img.journal { ATTR_JOURNALED } else { 0 },
    );
    h.extend_from_slice(if img.journal { b"HFSJ" } else { b"10.0" });
    put32(&mut h, jib);
    for _ in 0..4 {
        put32(&mut h, 0x7C00_0000);
    }
    put32(&mut h, files);
    put32(&mut h, folders);
    put32(&mut h, img.block_size);
    put32(&mut h, total_blocks);
    put32(&mut h, total_blocks - a.next - 1);
    put32(&mut h, a.next);
    put32(&mut h, img.block_size * 4);
    put32(&mut h, img.block_size * 4);
    put32(&mut h, plan.next_id);
    put32(&mut h, 1);
    put32(&mut h, 0);
    put32(&mut h, 1);
    put32(&mut h, ROOT_FOLDER_ID);
    h.resize(112, 0);
    for f in [
        &alloc_fork,
        &ext_fork,
        &cat_fork,
        &att_fork,
        &Fork::default(),
    ] {
        h.extend(fork_bytes(f));
    }
    vol[HEADER_OFFSET..HEADER_OFFSET + 512].copy_from_slice(&h);
    let alt = vol.len() - 1024;
    vol[alt..alt + 512].copy_from_slice(&h);
    vol
}

/// `volume` embedded in an HFS wrapper whose allocation blocks are 512
/// bytes and start at sector `first`, the volume at block `start`. The
/// wrapper is only the master directory block fields that locate it.
pub fn wrap(volume: &[u8], first: u16, start: u16) -> Vec<u8> {
    let count = volume.len().div_ceil(512) as u16;
    let offset = usize::from(first) * 512 + usize::from(start) * 512;
    let mut out = vec![0u8; offset + usize::from(count) * 512 + 1024];
    out[offset..offset + volume.len()].copy_from_slice(volume);
    let m = HEADER_OFFSET;
    set16(&mut out, m, SIGNATURE_HFS);
    set16(&mut out, m + 0x12, start + count + 2);
    set32(&mut out, m + 0x14, 512);
    set16(&mut out, m + 0x1C, first);
    out[m + 0x24] = 7;
    out[m + 0x25..m + 0x2C].copy_from_slice(b"Wrapper");
    set16(&mut out, m + 0x7C, SIGNATURE_HFS_PLUS);
    set16(&mut out, m + 0x7E, start);
    set16(&mut out, m + 0x80, count);
    out
}
