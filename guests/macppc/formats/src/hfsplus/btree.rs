//! HFS+ B-trees: the header node, node descriptors, the record offset table
//! at each node's end, index and leaf records, descent from the root to a
//! key and walks along the leaf chain. The catalog, extents overflow and
//! attributes files are all such trees; their keys are compared by the
//! caller.

use std::cmp::Ordering;

use crate::be;
use crate::error::{Error, Result};

/// The size of a node descriptor.
pub const NODE_DESCRIPTOR_LEN: usize = 14;
/// The size of the header record.
pub const HEADER_RECORD_LEN: usize = 106;
/// `attributes` bit: `keyLength` is 16 bits (`kBTBigKeysMask`).
pub const BIG_KEYS: u32 = 0x0000_0002;
/// `attributes` bit: index keys take their own length
/// (`kBTVariableIndexKeysMask`); otherwise every index key is
/// `maxKeyLength` bytes.
pub const VARIABLE_INDEX_KEYS: u32 = 0x0000_0004;
/// The most levels a tree may have.
pub const MAX_DEPTH: u16 = 16;

/// What a node holds (`kind`).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum NodeKind {
    /// -1: leaf records.
    Leaf,
    /// 0: index records.
    Index,
    /// 1: the header node.
    Header,
    /// 2: a map node.
    Map,
    /// Any other value.
    Other(i8),
}

impl NodeKind {
    /// The kind of byte `v`.
    pub fn from_byte(v: u8) -> NodeKind {
        match v as i8 {
            -1 => NodeKind::Leaf,
            0 => NodeKind::Index,
            1 => NodeKind::Header,
            2 => NodeKind::Map,
            v => NodeKind::Other(v),
        }
    }
}

/// A node descriptor.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct NodeDescriptor {
    /// `fLink`: the next node of the same kind and level, or 0.
    pub f_link: u32,
    /// `bLink`: the previous node, or 0.
    pub b_link: u32,
    /// `kind`.
    pub kind: NodeKind,
    /// `height`: 1 for leaves, one more for each index level.
    pub height: u8,
    /// `numRecords`.
    pub num_records: u16,
}

/// The header record of node 0.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Header {
    /// `treeDepth`.
    pub tree_depth: u16,
    /// `rootNode`, 0 for an empty tree.
    pub root_node: u32,
    /// `leafRecords`.
    pub leaf_records: u32,
    /// `firstLeafNode`.
    pub first_leaf_node: u32,
    /// `lastLeafNode`.
    pub last_leaf_node: u32,
    /// `nodeSize`: a power of two from 512 to 32768.
    pub node_size: u16,
    /// `maxKeyLength`.
    pub max_key_length: u16,
    /// `totalNodes`.
    pub total_nodes: u32,
    /// `freeNodes`.
    pub free_nodes: u32,
    /// `clumpSize`.
    pub clump_size: u32,
    /// `btreeType`: 0 for the special files' trees.
    pub btree_type: u8,
    /// `keyCompareType`: on HFSX catalogs 0xCF or 0xBC.
    pub key_compare_type: u8,
    /// `attributes`.
    pub attributes: u32,
}

/// A node, its records cut out by the offset table.
#[derive(Debug, Clone)]
pub struct Node<'t> {
    /// The node number.
    pub number: u32,
    /// The descriptor.
    pub descriptor: NodeDescriptor,
    /// The records in order.
    pub records: Vec<&'t [u8]>,
}

/// A leaf record's place: node number and record index.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Cursor {
    /// The leaf node.
    pub node: u32,
    /// The record in it.
    pub index: usize,
}

/// A B-tree read whole from its file's bytes.
#[derive(Debug, Clone)]
pub struct BTree {
    bytes: Vec<u8>,
    /// The header record.
    pub header: Header,
}

impl BTree {
    /// Read a tree from the bytes of its file.
    ///
    /// # Errors
    ///
    /// The header node is short, the node size is not a power of two from
    /// 512 to 32768, the file is not whole nodes, or the tree is deeper than
    /// [`MAX_DEPTH`].
    pub fn parse(bytes: Vec<u8>) -> Result<BTree> {
        if bytes.is_empty() {
            return Err(Error::Empty);
        }
        let h = NODE_DESCRIPTOR_LEN;
        be::slice(&bytes, h, HEADER_RECORD_LEN, "B-tree header record")?;
        let kind = NodeKind::from_byte(be::slice(&bytes, 8, 1, "node kind")?[0]);
        if kind != NodeKind::Header {
            return Err(Error::Malformed(format!(
                "B-tree node 0 is {kind:?}, not the header node"
            )));
        }
        let header = Header {
            tree_depth: be::u16(&bytes, h, "treeDepth")?,
            root_node: be::u32(&bytes, h + 2, "rootNode")?,
            leaf_records: be::u32(&bytes, h + 6, "leafRecords")?,
            first_leaf_node: be::u32(&bytes, h + 10, "firstLeafNode")?,
            last_leaf_node: be::u32(&bytes, h + 14, "lastLeafNode")?,
            node_size: be::u16(&bytes, h + 18, "nodeSize")?,
            max_key_length: be::u16(&bytes, h + 20, "maxKeyLength")?,
            total_nodes: be::u32(&bytes, h + 22, "totalNodes")?,
            free_nodes: be::u32(&bytes, h + 26, "freeNodes")?,
            clump_size: be::u32(&bytes, h + 32, "clumpSize")?,
            btree_type: bytes[h + 36],
            key_compare_type: bytes[h + 37],
            attributes: be::u32(&bytes, h + 38, "B-tree attributes")?,
        };
        let ns = header.node_size;
        if !(512..=32768).contains(&ns) || !ns.is_power_of_two() {
            return Err(Error::Malformed(format!("B-tree nodeSize {ns}")));
        }
        if header.tree_depth > MAX_DEPTH {
            return Err(Error::Unsupported(format!(
                "B-tree treeDepth {}",
                header.tree_depth
            )));
        }
        if header.attributes & BIG_KEYS == 0 {
            return Err(Error::Unsupported(
                "B-tree without 16-bit keyLength (kBTBigKeysMask)".into(),
            ));
        }
        let nodes = bytes.len() / usize::from(ns);
        if (header.total_nodes as usize) > nodes {
            return Err(Error::Truncated("B-tree nodes"));
        }
        Ok(BTree { bytes, header })
    }

    /// Node `n` with its descriptor and records.
    ///
    /// # Errors
    ///
    /// `n` is past `totalNodes`, or the offset table is out of order or
    /// outside the node.
    pub fn node(&self, n: u32) -> Result<Node<'_>> {
        if n >= self.header.total_nodes {
            return Err(Error::Malformed(format!(
                "B-tree node {n} past totalNodes {}",
                self.header.total_nodes
            )));
        }
        let ns = usize::from(self.header.node_size);
        let b = be::slice(&self.bytes, n as usize * ns, ns, "B-tree node")?;
        let descriptor = NodeDescriptor {
            f_link: be::u32(b, 0, "fLink")?,
            b_link: be::u32(b, 4, "bLink")?,
            kind: NodeKind::from_byte(b[8]),
            height: b[9],
            num_records: be::u16(b, 10, "numRecords")?,
        };
        let count = usize::from(descriptor.num_records);
        let table = ns
            .checked_sub(2 * (count + 1))
            .filter(|&t| t >= NODE_DESCRIPTOR_LEN)
            .ok_or_else(|| Error::Malformed(format!("B-tree node {n}: {count} records")))?;
        let offset = |i: usize| be::u16(b, ns - 2 * (i + 1), "record offset").map(usize::from);
        let mut records = Vec::with_capacity(count);
        let mut at = offset(0)?;
        for i in 0..count {
            let end = offset(i + 1)?;
            if at < NODE_DESCRIPTOR_LEN || end < at || end > table {
                return Err(Error::Malformed(format!(
                    "B-tree node {n}: record {i} spans {at}..{end}"
                )));
            }
            records.push(&b[at..end]);
            at = end;
        }
        Ok(Node {
            number: n,
            descriptor,
            records,
        })
    }

    /// The key of a record, its `keyLength` field included.
    ///
    /// # Errors
    ///
    /// The record is shorter than its key.
    pub fn key<'r>(&self, record: &'r [u8]) -> Result<&'r [u8]> {
        let len = usize::from(be::u16(record, 0, "keyLength")?);
        be::slice(record, 0, len + 2, "B-tree key")
    }

    /// The data of a leaf record: the bytes after its key, from an even
    /// offset.
    ///
    /// # Errors
    ///
    /// The record is shorter than its key.
    pub fn data<'r>(&self, record: &'r [u8]) -> Result<&'r [u8]> {
        let len = usize::from(be::u16(record, 0, "keyLength")?);
        let at = (len + 2).next_multiple_of(2);
        record
            .get(at..)
            .ok_or(Error::Truncated("B-tree record data"))
    }

    /// The child node of an index record.
    ///
    /// # Errors
    ///
    /// The record is shorter than its key and pointer.
    pub fn child(&self, record: &[u8]) -> Result<u32> {
        let len = if self.header.attributes & VARIABLE_INDEX_KEYS != 0 {
            usize::from(be::u16(record, 0, "keyLength")?)
        } else {
            usize::from(self.header.max_key_length)
        };
        be::u32(record, len + 2, "index node pointer")
    }

    /// The first leaf record whose key is not less than the target, found
    /// by descent from the root. `cmp` orders a key (with its `keyLength`)
    /// against the target. `None` when every key is less, or the tree is
    /// empty.
    ///
    /// # Errors
    ///
    /// A node on the way is malformed, of the wrong kind or height, or
    /// `cmp` fails.
    pub fn seek(&self, cmp: impl Fn(&[u8]) -> Result<Ordering>) -> Result<Option<Cursor>> {
        let h = &self.header;
        if h.root_node == 0 || h.tree_depth == 0 {
            return Ok(None);
        }
        let mut n = h.root_node;
        let mut height = h.tree_depth;
        loop {
            let node = self.node(n)?;
            if u16::from(node.descriptor.height) != height {
                return Err(Error::Malformed(format!(
                    "B-tree node {n} has height {}, expected {height}",
                    node.descriptor.height
                )));
            }
            if height == 1 {
                if node.descriptor.kind != NodeKind::Leaf {
                    return Err(Error::Malformed(format!("B-tree node {n} is not a leaf")));
                }
                for (i, r) in node.records.iter().enumerate() {
                    if cmp(self.key(r)?)? != Ordering::Less {
                        return Ok(Some(Cursor { node: n, index: i }));
                    }
                }
                let next = node.descriptor.f_link;
                return Ok((next != 0).then_some(Cursor {
                    node: next,
                    index: 0,
                }));
            }
            if node.descriptor.kind != NodeKind::Index || node.records.is_empty() {
                return Err(Error::Malformed(format!(
                    "B-tree node {n} is not a non-empty index node"
                )));
            }
            let mut pick = node.records[0];
            for r in &node.records[1..] {
                if cmp(self.key(r)?)? == Ordering::Greater {
                    break;
                }
                pick = r;
            }
            n = self.child(pick)?;
            height -= 1;
        }
    }

    /// Call `f` on each leaf record from `start` along the leaf chain until
    /// it returns `false` or the chain ends.
    ///
    /// # Errors
    ///
    /// A leaf is malformed, the chain is longer than `totalNodes`, or `f`
    /// fails.
    pub fn walk(&self, start: Cursor, mut f: impl FnMut(&[u8]) -> Result<bool>) -> Result<()> {
        let mut n = start.node;
        let mut skip = start.index;
        let mut steps = 0u32;
        while n != 0 {
            steps += 1;
            if steps > self.header.total_nodes {
                return Err(Error::Malformed("B-tree leaf chain loops".into()));
            }
            let node = self.node(n)?;
            if node.descriptor.kind != NodeKind::Leaf {
                return Err(Error::Malformed(format!("B-tree node {n} is not a leaf")));
            }
            for r in node.records.iter().skip(skip) {
                if !f(r)? {
                    return Ok(());
                }
            }
            skip = 0;
            n = node.descriptor.f_link;
        }
        Ok(())
    }

    /// Every leaf record in key order, from `firstLeafNode`.
    ///
    /// # Errors
    ///
    /// As for [`BTree::walk`].
    pub fn leaf_records(&self) -> Result<Vec<&[u8]>> {
        let mut out = Vec::new();
        if self.header.first_leaf_node == 0 {
            return Ok(out);
        }
        let mut n = self.header.first_leaf_node;
        let mut steps = 0u32;
        while n != 0 {
            steps += 1;
            if steps > self.header.total_nodes {
                return Err(Error::Malformed("B-tree leaf chain loops".into()));
            }
            let node = self.node(n)?;
            if node.descriptor.kind != NodeKind::Leaf {
                return Err(Error::Malformed(format!("B-tree node {n} is not a leaf")));
            }
            out.extend(node.records);
            n = node.descriptor.f_link;
        }
        Ok(out)
    }
}
