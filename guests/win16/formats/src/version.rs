//! `RT_VERSION`: the 16-bit `VS_VERSIONINFO` tree.

use crate::error::Result;
use crate::reader::Reader;

/// The signature of a `VS_FIXEDFILEINFO`.
pub const FIXED_SIGNATURE: u32 = 0xFEEF_04BD;

/// The fixed file information.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct FixedFileInfo {
    /// Structure version.
    pub struc_version: u32,
    /// File version, high then low word pair.
    pub file_version: u64,
    /// Product version.
    pub product_version: u64,
    /// Which flags are valid.
    pub file_flags_mask: u32,
    /// Flags.
    pub file_flags: u32,
    /// Operating system.
    pub file_os: u32,
    /// File type.
    pub file_type: u32,
    /// File subtype.
    pub file_subtype: u32,
    /// Date, high and low.
    pub file_date: u64,
}

/// One node of the tree.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Node {
    /// The key.
    pub key: Vec<u8>,
    /// The value bytes (for a string node, the text with its NUL).
    pub value: Vec<u8>,
    /// The child nodes.
    pub children: Vec<Node>,
}

/// A version resource.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct VersionInfo {
    /// The root node (`VS_VERSION_INFO`).
    pub root: Node,
    /// The fixed information, when the root carries it.
    pub fixed: Option<FixedFileInfo>,
}

/// A version string's language/code page key, name, and text.
pub type VersionString<'a> = (&'a [u8], &'a [u8], &'a [u8]);

impl VersionInfo {
    /// The key and value pairs of every `StringFileInfo` block, each with
    /// the block's language and code page key.
    #[must_use]
    pub fn strings(&self) -> Vec<VersionString<'_>> {
        let mut out = Vec::new();
        for info in self
            .root
            .children
            .iter()
            .filter(|c| c.key == b"StringFileInfo")
        {
            for table in &info.children {
                for s in &table.children {
                    let text = s.value.strip_suffix(&[0]).unwrap_or(&s.value);
                    out.push((table.key.as_slice(), s.key.as_slice(), text));
                }
            }
        }
        out
    }

    /// The `(language, code page)` pairs of the `Translation` value.
    #[must_use]
    pub fn translations(&self) -> Vec<(u16, u16)> {
        let mut out = Vec::new();
        for info in self
            .root
            .children
            .iter()
            .filter(|c| c.key == b"VarFileInfo")
        {
            for var in info.children.iter().filter(|c| c.key == b"Translation") {
                for p in var.value.as_chunks::<4>().0 {
                    out.push((
                        u16::from_le_bytes([p[0], p[1]]),
                        u16::from_le_bytes([p[2], p[3]]),
                    ));
                }
            }
        }
        out
    }
}

impl Drop for Node {
    fn drop(&mut self) {
        let mut pending = std::mem::take(&mut self.children);
        while let Some(mut node) = pending.pop() {
            pending.append(&mut node.children);
        }
    }
}

fn node(data: &[u8], at: usize) -> Result<(Node, usize, usize)> {
    let mut r = Reader::new(&data[at..], "version");
    let len = usize::from(r.u16()?);
    let vlen = usize::from(r.u16()?);
    if len < 5 || len > r.b.len() {
        return Err(r.fail("node length"));
    }
    r.b = &r.b[..len];
    let key = r.sz()?;
    r.at = r.at.next_multiple_of(4).min(len);
    let value = r.bytes(vlen)?.to_vec();
    Ok((
        Node {
            key,
            value,
            children: Vec::new(),
        },
        at + r.at.next_multiple_of(4).min(len),
        at + len,
    ))
}

fn tree(data: &[u8]) -> Result<Node> {
    let mut current = node(data, 0)?;
    let mut parents = Vec::new();
    loop {
        if current.1 < current.2 {
            let child = node(&data[..current.2], current.1)?;
            current.1 = child.2.next_multiple_of(4);
            parents.push(std::mem::replace(&mut current, child));
        } else {
            let Some(mut parent) = parents.pop() else {
                return Ok(current.0);
            };
            parent.0.children.push(current.0);
            current = parent;
        }
    }
}

/// Read a version resource.
///
/// coverage: win16/resources 16
pub fn parse(data: &[u8]) -> Result<VersionInfo> {
    let root = tree(data)?;
    let fixed = if root.value.len() >= 52 && le32(&root.value, 0) == FIXED_SIGNATURE {
        let v = &root.value;
        let pair = |at: usize| (u64::from(le32(v, at)) << 32) | u64::from(le32(v, at + 4));
        Some(FixedFileInfo {
            struc_version: le32(v, 4),
            file_version: pair(8),
            product_version: pair(16),
            file_flags_mask: le32(v, 24),
            file_flags: le32(v, 28),
            file_os: le32(v, 32),
            file_type: le32(v, 36),
            file_subtype: le32(v, 40),
            file_date: pair(44),
        })
    } else {
        None
    };
    Ok(VersionInfo { root, fixed })
}

fn le32(b: &[u8], at: usize) -> u32 {
    crate::le32(b, at)
}
