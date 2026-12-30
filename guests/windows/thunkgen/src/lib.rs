//! relift-windows-thunkgen: reads the Win32 metadata (`Windows.Win32.winmd`
//! from microsoft/windows-rs, MIT OR Apache-2.0, fetched at generation time
//! and pinned by sha256) and writes the callback table the Windows guest's
//! runtime uses: for every exported function, the parameters whose type is
//! a function pointer (a delegate in the metadata) and the function pointer
//! fields of structures its pointer parameters point at, with their
//! offsets in the x86-64 layout. Design: `.work/design/windows-guest.md` 3.3.

pub mod md;
pub mod signature;

use std::collections::{BTreeMap, BTreeSet};
use std::fmt;

use md::{Md, decode_compressed, tbl};

/// A generator error.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Error(pub String);

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(&self.0)
    }
}

impl std::error::Error for Error {}

/// A type as the generator lays it out.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Ty {
    /// A scalar of this many bytes.
    Prim(u32),
    /// A data pointer.
    Ptr(Box<Ty>),
    /// A function pointer.
    Delegate,
    /// A structure or union (TypeDef row).
    Struct(u32),
    /// A fixed array.
    Array(Box<Ty>, u32),
    /// Nothing (`void`).
    Void,
}

/// What a TypeDef is.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Kind {
    Delegate,
    Enum,
    Struct,
    Other,
}

/// The metadata with its type index.
pub struct Win32 {
    md: Md,
    by_name: BTreeMap<(String, String), u32>,
    kinds: Vec<Kind>,
    packs: BTreeMap<u32, u32>,
    offsets: BTreeMap<u32, u32>,
    layouts: std::cell::RefCell<BTreeMap<u32, (u32, u32)>>,
}

/// A function's callback positions, as callback table items.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Func {
    /// The function's name.
    pub name: String,
    /// The items (`arg:N`, `field:N:OFFSET`).
    pub items: Vec<String>,
}

impl Win32 {
    /// Indexes the metadata `bytes`.
    ///
    /// # Errors
    ///
    /// The metadata does not read.
    pub fn new(bytes: Vec<u8>) -> Result<Win32, Error> {
        let md = Md::parse(bytes)?;
        let n = md.rows(tbl::TYPE_DEF);
        let mut by_name = BTreeMap::new();
        for r in 1..=n {
            by_name
                .entry((
                    md.str_col(tbl::TYPE_DEF, r, 2).to_string(),
                    md.str_col(tbl::TYPE_DEF, r, 1).to_string(),
                ))
                .or_insert(r);
        }
        let packs = (1..=md.rows(tbl::CLASS_LAYOUT))
            .map(|k| {
                (
                    md.col(tbl::CLASS_LAYOUT, k, 2),
                    md.col(tbl::CLASS_LAYOUT, k, 0),
                )
            })
            .collect();
        let offsets = (1..=md.rows(tbl::FIELD_LAYOUT))
            .map(|k| {
                (
                    md.col(tbl::FIELD_LAYOUT, k, 1),
                    md.col(tbl::FIELD_LAYOUT, k, 0),
                )
            })
            .collect();
        let mut w = Win32 {
            md,
            by_name,
            kinds: Vec::new(),
            packs,
            offsets,
            layouts: std::cell::RefCell::new(BTreeMap::new()),
        };
        w.kinds = (0..=n)
            .map(|r| if r == 0 { Kind::Other } else { w.kind_of(r) })
            .collect();
        Ok(w)
    }

    fn type_name(&self, coded: u32) -> (String, String) {
        let (t, i) = (coded & 3, coded >> 2);
        match t {
            0 => (
                self.md.str_col(tbl::TYPE_DEF, i, 2).to_string(),
                self.md.str_col(tbl::TYPE_DEF, i, 1).to_string(),
            ),
            1 => (
                self.md.str_col(tbl::TYPE_REF, i, 2).to_string(),
                self.md.str_col(tbl::TYPE_REF, i, 1).to_string(),
            ),
            _ => (String::new(), String::new()),
        }
    }

    fn kind_of(&self, r: u32) -> Kind {
        let ext = self.md.col(tbl::TYPE_DEF, r, 3);
        if ext == 0 {
            return Kind::Other;
        }
        let (ns, name) = self.type_name(ext);
        match (ns.as_str(), name.as_str()) {
            ("System", "MulticastDelegate") => Kind::Delegate,
            ("System", "Enum") => Kind::Enum,
            ("System", "ValueType") => Kind::Struct,
            _ => Kind::Other,
        }
    }

    /// The TypeDef row a TypeDefOrRef coded index names, if it is in this file.
    fn resolve(&self, coded: u32) -> Option<u32> {
        match coded & 3 {
            0 => Some(coded >> 2),
            1 => {
                let k = self.type_name(coded);
                self.by_name.get(&k).copied()
            }
            _ => None,
        }
    }

    fn named(&self, coded: u32) -> Ty {
        let (ns, name) = self.type_name(coded);
        if ns == "System" && name == "Guid" {
            return Ty::Struct(0);
        }
        let Some(r) = self.resolve(coded) else {
            return Ty::Prim(8);
        };
        match self.kinds[r as usize] {
            Kind::Delegate => Ty::Delegate,
            Kind::Enum => Ty::Prim(self.enum_size(r)),
            Kind::Struct => Ty::Struct(r),
            Kind::Other => Ty::Prim(8),
        }
    }

    fn enum_size(&self, r: u32) -> u32 {
        let (a, b) = self.md.list(tbl::TYPE_DEF, r, 4, tbl::FIELD);
        for f in a..b {
            if self.md.col(tbl::FIELD, f, 0) & 0x10 == 0 {
                let sig = self.md.blob(self.md.col(tbl::FIELD, f, 2));
                if let Some(Ty::Prim(n)) = sig.get(1..).map(|s| self.ty(s).0) {
                    return n;
                }
            }
        }
        4
    }

    /// Decodes the type at the start of `s`: the type and bytes read.
    pub fn ty(&self, s: &[u8]) -> (Ty, usize) {
        let Some(&b) = s.first() else {
            return (Ty::Void, 0);
        };
        let rest = &s[1..];
        match b {
            0x01 => (Ty::Void, 1),
            0x02 | 0x04 | 0x05 => (Ty::Prim(1), 1),
            0x03 | 0x06 | 0x07 => (Ty::Prim(2), 1),
            0x08 | 0x09 | 0x0C => (Ty::Prim(4), 1),
            0x0A | 0x0B | 0x0D | 0x18 | 0x19 => (Ty::Prim(8), 1),
            0x0E | 0x1C => (Ty::Prim(8), 1),
            0x0F | 0x10 => {
                let (t, n) = self.ty(rest);
                (Ty::Ptr(Box::new(t)), 1 + n)
            }
            0x11 | 0x12 => {
                let (v, n) = decode_compressed(rest);
                (self.named(v), 1 + n)
            }
            0x14 => {
                let (t, n) = self.ty(rest);
                let mut p = 1 + n;
                let (rank, k) = decode_compressed(&s[p..]);
                p += k;
                let (nsizes, k) = decode_compressed(&s[p..]);
                p += k;
                let mut count = 1u32;
                for _ in 0..nsizes {
                    let (v, k) = decode_compressed(&s[p..]);
                    p += k;
                    count = count.saturating_mul(v);
                }
                let (nlo, k) = decode_compressed(&s[p..]);
                p += k;
                for _ in 0..nlo {
                    let (_, k) = decode_compressed(&s[p..]);
                    p += k;
                }
                let _ = rank;
                (Ty::Array(Box::new(t), count), p)
            }
            0x1D => {
                let (t, n) = self.ty(rest);
                (Ty::Ptr(Box::new(t)), 1 + n)
            }
            0x1B => (Ty::Delegate, s.len()),
            0x1F | 0x20 => {
                let (_, n) = decode_compressed(rest);
                let (t, m) = self.ty(&rest[n..]);
                (t, 1 + n + m)
            }
            _ => (Ty::Prim(8), s.len()),
        }
    }

    /// Size and alignment of `t` on x86-64.
    pub fn layout(&self, t: &Ty) -> (u32, u32) {
        match t {
            Ty::Void => (0, 1),
            Ty::Prim(n) => (*n, (*n).max(1)),
            Ty::Ptr(_) | Ty::Delegate => (8, 8),
            Ty::Struct(0) => (16, 4),
            Ty::Struct(r) => self.struct_layout(*r),
            Ty::Array(e, n) => {
                let (s, a) = self.layout(e);
                (s * n, a)
            }
        }
    }

    fn fields(&self, r: u32) -> Vec<(u32, Ty)> {
        let (a, b) = self.md.list(tbl::TYPE_DEF, r, 4, tbl::FIELD);
        let explicit = self.md.col(tbl::TYPE_DEF, r, 0) & 0x18 == 0x10;
        let pack = self.pack(r);
        let mut off = 0u32;
        let mut out = Vec::new();
        for f in a..b {
            if self.md.col(tbl::FIELD, f, 0) & 0x50 != 0 {
                continue;
            }
            let sig = self.md.blob(self.md.col(tbl::FIELD, f, 2));
            let t = sig.get(1..).map_or(Ty::Void, |s| self.ty(s).0);
            let (size, mut al) = self.layout(&t);
            if pack != 0 {
                al = al.min(pack);
            }
            let at = if explicit {
                self.field_offset(f)
            } else {
                off = off.div_ceil(al) * al;
                let at = off;
                off += size;
                at
            };
            out.push((at, t));
        }
        out
    }

    fn pack(&self, r: u32) -> u32 {
        self.packs.get(&r).copied().unwrap_or(0)
    }

    fn field_offset(&self, f: u32) -> u32 {
        self.offsets.get(&f).copied().unwrap_or(0)
    }

    fn struct_layout(&self, r: u32) -> (u32, u32) {
        if let Some(l) = self.layouts.borrow().get(&r) {
            return *l;
        }
        self.layouts.borrow_mut().insert(r, (8, 8));
        let pack = self.pack(r);
        let mut size = 0u32;
        let mut align = 1u32;
        for (at, t) in self.fields(r) {
            let (s, mut a) = self.layout(&t);
            if pack != 0 {
                a = a.min(pack);
            }
            align = align.max(a);
            size = size.max(at + s);
        }
        let size = size.div_ceil(align) * align;
        self.layouts.borrow_mut().insert(r, (size, align));
        (size, align)
    }

    /// The offsets of the function pointer fields of structure `r`, nested
    /// structures and fixed arrays included.
    pub fn delegate_fields(&self, r: u32, base: u32, depth: u32, out: &mut BTreeSet<u32>) {
        if depth > 8 || r == 0 {
            return;
        }
        for (at, t) in self.fields(r) {
            match t {
                Ty::Delegate => {
                    out.insert(base + at);
                }
                Ty::Struct(s) => self.delegate_fields(s, base + at, depth + 1, out),
                Ty::Array(e, n) => {
                    if let Ty::Struct(s) = *e {
                        let (size, _) = self.struct_layout(s);
                        for i in 0..n.min(64) {
                            self.delegate_fields(s, base + at + i * size, depth + 1, out);
                        }
                    } else if *e == Ty::Delegate {
                        for i in 0..n.min(64) {
                            out.insert(base + at + 8 * i);
                        }
                    }
                }
                _ => {}
            }
        }
    }

    fn method_callbacks(&self, m: u32) -> BTreeSet<String> {
        let sig = self.md.blob(self.md.col(tbl::METHOD_DEF, m, 4));
        let mut p = 1;
        if sig.first().is_some_and(|c| c & 0x10 != 0) {
            p += decode_compressed(&sig[p..]).1;
        }
        let (count, n) = decode_compressed(&sig[p..]);
        p += n;
        let (_, n) = self.ty(&sig[p..]);
        p += n;
        let mut items = BTreeSet::new();
        for i in 0..count {
            if p >= sig.len() {
                break;
            }
            let (t, n) = self.ty(&sig[p..]);
            p += n;
            match t {
                Ty::Delegate => {
                    items.insert(format!("arg:{i}"));
                }
                Ty::Ptr(inner) => {
                    if let Ty::Struct(s) = *inner {
                        let mut offs = BTreeSet::new();
                        self.delegate_fields(s, 0, 0, &mut offs);
                        for o in offs {
                            items.insert(format!("field:{i}:{o}"));
                        }
                    }
                }
                _ => {}
            }
        }
        items
    }

    /// Every function an ImplMap exports with a callback position.
    pub fn functions(&self) -> Vec<Func> {
        let mut out: BTreeMap<String, BTreeSet<String>> = BTreeMap::new();
        for k in 1..=self.md.rows(tbl::IMPL_MAP) {
            let fwd = self.md.col(tbl::IMPL_MAP, k, 1);
            if fwd & 1 != 1 {
                continue;
            }
            let m = fwd >> 1;
            let name = self.md.str_col(tbl::IMPL_MAP, k, 2).to_string();
            let items = self.method_callbacks(m);
            if !items.is_empty() {
                out.entry(name).or_default().extend(items);
            }
        }
        out.into_iter()
            .map(|(name, items)| Func {
                name,
                items: items.into_iter().collect(),
            })
            .collect()
    }
}

/// The callback table text for `funcs`, with a header naming the source.
pub fn table(funcs: &[Func], source: &str) -> String {
    let mut s = format!(
        "# Generated by relift-win-thunkgen from {source}; do not edit.\n# Function pointer parameters and fields of the Win32 metadata.\n"
    );
    for f in funcs {
        s.push_str(&f.name);
        for i in &f.items {
            s.push(' ');
            s.push_str(i);
        }
        s.push('\n');
    }
    s
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn compressed_integers_read_in_all_three_widths() {
        assert_eq!(decode_compressed(&[0x03]), (3, 1));
        assert_eq!(decode_compressed(&[0x80, 0x80]), (0x80, 2));
        assert_eq!(decode_compressed(&[0xC0, 0x00, 0x40, 0x00]), (0x4000, 4));
    }

    #[test]
    fn the_table_lists_one_line_per_function() {
        let t = table(
            &[Func {
                name: "CreateThread".into(),
                items: vec!["arg:2".into()],
            }],
            "x",
        );
        assert!(t.ends_with("CreateThread arg:2\n"));
    }
}
