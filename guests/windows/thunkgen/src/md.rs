//! An ECMA-335 metadata reader for Windows metadata files (`.winmd`): the
//! tables, heaps and signature blobs the generator needs.

use std::collections::BTreeMap;

use crate::Error;

/// Table numbers (ECMA-335 II.22).
pub mod tbl {
    /// Module.
    pub const MODULE: usize = 0x00;
    /// TypeRef.
    pub const TYPE_REF: usize = 0x01;
    /// TypeDef.
    pub const TYPE_DEF: usize = 0x02;
    /// FieldPtr.
    pub const FIELD_PTR: usize = 0x03;
    /// Field.
    pub const FIELD: usize = 0x04;
    /// MethodPtr.
    pub const METHOD_PTR: usize = 0x05;
    /// MethodDef.
    pub const METHOD_DEF: usize = 0x06;
    /// ParamPtr.
    pub const PARAM_PTR: usize = 0x07;
    /// Param.
    pub const PARAM: usize = 0x08;
    /// InterfaceImpl.
    pub const INTERFACE_IMPL: usize = 0x09;
    /// MemberRef.
    pub const MEMBER_REF: usize = 0x0A;
    /// Constant.
    pub const CONSTANT: usize = 0x0B;
    /// CustomAttribute.
    pub const CUSTOM_ATTRIBUTE: usize = 0x0C;
    /// FieldMarshal.
    pub const FIELD_MARSHAL: usize = 0x0D;
    /// DeclSecurity.
    pub const DECL_SECURITY: usize = 0x0E;
    /// ClassLayout.
    pub const CLASS_LAYOUT: usize = 0x0F;
    /// FieldLayout.
    pub const FIELD_LAYOUT: usize = 0x10;
    /// StandAloneSig.
    pub const STAND_ALONE_SIG: usize = 0x11;
    /// EventMap.
    pub const EVENT_MAP: usize = 0x12;
    /// Event.
    pub const EVENT: usize = 0x14;
    /// PropertyMap.
    pub const PROPERTY_MAP: usize = 0x15;
    /// Property.
    pub const PROPERTY: usize = 0x17;
    /// MethodSemantics.
    pub const METHOD_SEMANTICS: usize = 0x18;
    /// MethodImpl.
    pub const METHOD_IMPL: usize = 0x19;
    /// ModuleRef.
    pub const MODULE_REF: usize = 0x1A;
    /// TypeSpec.
    pub const TYPE_SPEC: usize = 0x1B;
    /// ImplMap.
    pub const IMPL_MAP: usize = 0x1C;
    /// FieldRVA.
    pub const FIELD_RVA: usize = 0x1D;
    /// Assembly.
    pub const ASSEMBLY: usize = 0x20;
    /// AssemblyRef.
    pub const ASSEMBLY_REF: usize = 0x23;
    /// NestedClass.
    pub const NESTED_CLASS: usize = 0x29;
    /// GenericParam.
    pub const GENERIC_PARAM: usize = 0x2A;
    /// GenericParamConstraint.
    pub const GENERIC_PARAM_CONSTRAINT: usize = 0x2C;
}

/// A column's kind.
#[derive(Clone, Copy)]
enum Col {
    U16,
    U32,
    Str,
    Guid,
    Blob,
    /// An index into one table.
    T(usize),
    /// A coded index over these tables.
    C(&'static [usize]),
}

const TYPE_DEF_OR_REF: &[usize] = &[tbl::TYPE_DEF, tbl::TYPE_REF, tbl::TYPE_SPEC];
const HAS_CONSTANT: &[usize] = &[tbl::FIELD, tbl::PARAM, tbl::PROPERTY];
const HAS_CUSTOM_ATTRIBUTE: &[usize] = &[
    tbl::METHOD_DEF,
    tbl::FIELD,
    tbl::TYPE_REF,
    tbl::TYPE_DEF,
    tbl::PARAM,
    tbl::INTERFACE_IMPL,
    tbl::MEMBER_REF,
    tbl::MODULE,
    tbl::DECL_SECURITY,
    tbl::PROPERTY,
    tbl::EVENT,
    tbl::STAND_ALONE_SIG,
    tbl::MODULE_REF,
    tbl::TYPE_SPEC,
    tbl::ASSEMBLY,
    tbl::ASSEMBLY_REF,
    0x26,
    0x27,
    0x28,
    tbl::GENERIC_PARAM,
    tbl::GENERIC_PARAM_CONSTRAINT,
    0x2B,
];
const HAS_FIELD_MARSHAL: &[usize] = &[tbl::FIELD, tbl::PARAM];
const HAS_DECL_SECURITY: &[usize] = &[tbl::TYPE_DEF, tbl::METHOD_DEF, tbl::ASSEMBLY];
const MEMBER_REF_PARENT: &[usize] = &[
    tbl::TYPE_DEF,
    tbl::TYPE_REF,
    tbl::MODULE_REF,
    tbl::METHOD_DEF,
    tbl::TYPE_SPEC,
];
const HAS_SEMANTICS: &[usize] = &[tbl::EVENT, tbl::PROPERTY];
const METHOD_DEF_OR_REF: &[usize] = &[tbl::METHOD_DEF, tbl::MEMBER_REF];
const MEMBER_FORWARDED: &[usize] = &[tbl::FIELD, tbl::METHOD_DEF];
const IMPLEMENTATION: &[usize] = &[0x26, tbl::ASSEMBLY_REF, 0x27];
const CUSTOM_ATTRIBUTE_TYPE: &[usize] = &[0x3F, 0x3F, tbl::METHOD_DEF, tbl::MEMBER_REF, 0x3F];
const RESOLUTION_SCOPE: &[usize] = &[
    tbl::MODULE,
    tbl::MODULE_REF,
    tbl::ASSEMBLY_REF,
    tbl::TYPE_REF,
];
const TYPE_OR_METHOD_DEF: &[usize] = &[tbl::TYPE_DEF, tbl::METHOD_DEF];

/// The columns of table `t`.
fn columns(t: usize) -> Option<&'static [Col]> {
    use Col::*;
    Some(match t {
        0x00 => &[U16, Str, Guid, Guid, Guid],
        0x01 => &[C(RESOLUTION_SCOPE), Str, Str],
        0x02 => &[
            U32,
            Str,
            Str,
            C(TYPE_DEF_OR_REF),
            T(tbl::FIELD),
            T(tbl::METHOD_DEF),
        ],
        0x03 => &[T(tbl::FIELD)],
        0x04 => &[U16, Str, Blob],
        0x05 => &[T(tbl::METHOD_DEF)],
        0x06 => &[U32, U16, U16, Str, Blob, T(tbl::PARAM)],
        0x07 => &[T(tbl::PARAM)],
        0x08 => &[U16, U16, Str],
        0x09 => &[T(tbl::TYPE_DEF), C(TYPE_DEF_OR_REF)],
        0x0A => &[C(MEMBER_REF_PARENT), Str, Blob],
        0x0B => &[U16, C(HAS_CONSTANT), Blob],
        0x0C => &[C(HAS_CUSTOM_ATTRIBUTE), C(CUSTOM_ATTRIBUTE_TYPE), Blob],
        0x0D => &[C(HAS_FIELD_MARSHAL), Blob],
        0x0E => &[U16, C(HAS_DECL_SECURITY), Blob],
        0x0F => &[U16, U32, T(tbl::TYPE_DEF)],
        0x10 => &[U32, T(tbl::FIELD)],
        0x11 => &[Blob],
        0x12 => &[T(tbl::TYPE_DEF), T(tbl::EVENT)],
        0x13 => &[T(tbl::EVENT)],
        0x14 => &[U16, Str, C(TYPE_DEF_OR_REF)],
        0x15 => &[T(tbl::TYPE_DEF), T(tbl::PROPERTY)],
        0x16 => &[T(tbl::PROPERTY)],
        0x17 => &[U16, Str, Blob],
        0x18 => &[U16, T(tbl::METHOD_DEF), C(HAS_SEMANTICS)],
        0x19 => &[T(tbl::TYPE_DEF), C(METHOD_DEF_OR_REF), C(METHOD_DEF_OR_REF)],
        0x1A => &[Str],
        0x1B => &[Blob],
        0x1C => &[U16, C(MEMBER_FORWARDED), Str, T(tbl::MODULE_REF)],
        0x1D => &[U32, T(tbl::FIELD)],
        0x1E => &[U32, U32],
        0x1F => &[U32],
        0x20 => &[U32, U16, U16, U16, U16, U32, Blob, Str, Str],
        0x21 => &[U32, T(tbl::ASSEMBLY_REF)],
        0x22 => &[U32, U32, U32, T(tbl::ASSEMBLY_REF)],
        0x23 => &[U16, U16, U16, U16, U32, Blob, Str, Str, Blob],
        0x24 => &[U32, T(tbl::ASSEMBLY_REF)],
        0x25 => &[U32, U32, U32, T(tbl::ASSEMBLY_REF)],
        0x26 => &[U32, Str, Blob],
        0x27 => &[U32, U32, Str, Str, C(IMPLEMENTATION)],
        0x28 => &[U32, U32, Str, C(IMPLEMENTATION)],
        0x29 => &[T(tbl::TYPE_DEF), T(tbl::TYPE_DEF)],
        0x2A => &[U16, U16, C(TYPE_OR_METHOD_DEF), Str],
        0x2B => &[C(METHOD_DEF_OR_REF), Blob],
        0x2C => &[T(tbl::GENERIC_PARAM), C(TYPE_DEF_OR_REF)],
        _ => return None,
    })
}

/// One table's place in the stream.
#[derive(Clone, Default)]
struct Table {
    rows: u32,
    at: usize,
    row: usize,
    offs: Vec<(usize, usize)>,
}

/// A metadata file read.
pub struct Md {
    data: Vec<u8>,
    strings: usize,
    blob: usize,
    tables: Vec<Table>,
}

fn u16_at(b: &[u8], o: usize) -> u16 {
    b.get(o..o + 2)
        .map_or(0, |s| u16::from_le_bytes([s[0], s[1]]))
}

fn u32_at(b: &[u8], o: usize) -> u32 {
    b.get(o..o + 4)
        .map_or(0, |s| u32::from_le_bytes([s[0], s[1], s[2], s[3]]))
}

impl Md {
    /// Reads the metadata of a `.winmd` file.
    ///
    /// # Errors
    ///
    /// Not a PE file with CLI metadata, or a table this reader does not know.
    pub fn parse(data: Vec<u8>) -> Result<Md, Error> {
        let bad = |w: &str| Error(format!("winmd: {w}"));
        let pe = u32_at(&data, 0x3C) as usize;
        if data.get(pe..pe + 4) != Some(b"PE\0\0") {
            return Err(bad("not a PE file"));
        }
        let fh = pe + 4;
        let nsec = usize::from(u16_at(&data, fh + 2));
        let opt = fh + 20;
        let opt_size = usize::from(u16_at(&data, fh + 16));
        let magic = u16_at(&data, opt);
        let dirs = opt + if magic == 0x20B { 112 } else { 96 };
        let cli_rva = u32_at(&data, dirs + 14 * 8);
        let st = opt + opt_size;
        let off = |rva: u32| -> Option<usize> {
            (0..nsec).find_map(|i| {
                let s = st + 40 * i;
                let va = u32_at(&data, s + 12);
                let vs = u32_at(&data, s + 8).max(u32_at(&data, s + 16));
                (rva >= va && rva < va + vs).then(|| (rva - va + u32_at(&data, s + 20)) as usize)
            })
        };
        let cli = off(cli_rva).ok_or_else(|| bad("no CLI header"))?;
        let md = off(u32_at(&data, cli + 8)).ok_or_else(|| bad("no metadata"))?;
        if u32_at(&data, md) != 0x424A_5342 {
            return Err(bad("bad metadata signature"));
        }
        let vlen = u32_at(&data, md + 12) as usize;
        let mut p = md + 16 + vlen + 2;
        let nstreams = usize::from(u16_at(&data, p));
        p += 2;
        let mut streams = BTreeMap::new();
        for _ in 0..nstreams {
            let so = u32_at(&data, p) as usize;
            let _size = u32_at(&data, p + 4);
            p += 8;
            let start = p;
            while data.get(p).is_some_and(|&c| c != 0) {
                p += 1;
            }
            let name = String::from_utf8_lossy(&data[start..p]).into_owned();
            p = (p + 4) & !3;
            streams.insert(name, md + so);
        }
        let t = *streams
            .get("#~")
            .or_else(|| streams.get("#-"))
            .ok_or_else(|| bad("no table stream"))?;
        let strings = *streams.get("#Strings").ok_or_else(|| bad("no strings"))?;
        let blob = *streams.get("#Blob").unwrap_or(&0);
        let heap = data[t + 6];
        let valid = u64::from(u32_at(&data, t + 8)) | (u64::from(u32_at(&data, t + 12)) << 32);
        let mut tables = vec![Table::default(); 64];
        let mut q = t + 24;
        for (i, tb) in tables.iter_mut().enumerate() {
            if valid >> i & 1 != 0 {
                tb.rows = u32_at(&data, q);
                q += 4;
            }
        }
        let rows: Vec<u32> = tables.iter().map(|x| x.rows).collect();
        let idx = |t: usize| {
            if rows.get(t).copied().unwrap_or(0) >= 0x1_0000 {
                4
            } else {
                2
            }
        };
        let coded = |ts: &[usize]| {
            let bits = usize::BITS - (ts.len() - 1).leading_zeros();
            let max = ts
                .iter()
                .map(|&t| rows.get(t).copied().unwrap_or(0))
                .max()
                .unwrap_or(0);
            if u64::from(max) < (1u64 << (16 - bits)) {
                2
            } else {
                4
            }
        };
        let str_w = if heap & 1 != 0 { 4 } else { 2 };
        let guid_w = if heap & 2 != 0 { 4 } else { 2 };
        let blob_w = if heap & 4 != 0 { 4 } else { 2 };
        for (i, tb) in tables.iter_mut().enumerate() {
            if tb.rows == 0 {
                continue;
            }
            let cols = columns(i).ok_or_else(|| bad(&format!("unknown table {i:#x}")))?;
            let mut o = 0;
            for c in cols {
                let w = match *c {
                    Col::U16 => 2,
                    Col::U32 => 4,
                    Col::Str => str_w,
                    Col::Guid => guid_w,
                    Col::Blob => blob_w,
                    Col::T(t) => idx(t),
                    Col::C(ts) => coded(ts),
                };
                tb.offs.push((o, w));
                o += w;
            }
            tb.row = o;
            tb.at = q;
            q += o * tb.rows as usize;
        }
        Ok(Md {
            data,
            strings,
            blob,
            tables,
        })
    }

    /// Rows in table `t`.
    pub fn rows(&self, t: usize) -> u32 {
        self.tables[t].rows
    }

    /// Column `c` of row `r` (1-based) of table `t`.
    pub fn col(&self, t: usize, r: u32, c: usize) -> u32 {
        let tb = &self.tables[t];
        let (o, w) = tb.offs[c];
        let at = tb.at + tb.row * (r as usize - 1) + o;
        if w == 2 {
            u32::from(u16_at(&self.data, at))
        } else {
            u32_at(&self.data, at)
        }
    }

    /// The string at heap offset `o`.
    pub fn string(&self, o: u32) -> &str {
        let s = self.strings + o as usize;
        let e = self.data[s..]
            .iter()
            .position(|&c| c == 0)
            .map_or(s, |n| s + n);
        std::str::from_utf8(&self.data[s..e]).unwrap_or("")
    }

    /// The blob at heap offset `o`.
    pub fn blob(&self, o: u32) -> &[u8] {
        let mut p = self.blob + o as usize;
        let (len, n) = decode_compressed(&self.data[p..]);
        p += n;
        &self.data[p..p + len as usize]
    }

    /// A string column.
    pub fn str_col(&self, t: usize, r: u32, c: usize) -> &str {
        self.string(self.col(t, r, c))
    }

    /// The row range `[first, end)` of a list column (TypeDef's fields and
    /// methods, MethodDef's params) of row `r`.
    pub fn list(&self, t: usize, r: u32, c: usize, target: usize) -> (u32, u32) {
        let first = self.col(t, r, c);
        let end = if r < self.rows(t) {
            self.col(t, r + 1, c)
        } else {
            self.rows(target) + 1
        };
        (first, end.max(first))
    }
}

/// An ECMA-335 compressed unsigned integer: value and bytes read.
pub fn decode_compressed(b: &[u8]) -> (u32, usize) {
    let Some(&b0) = b.first() else {
        return (0, 0);
    };
    if b0 & 0x80 == 0 {
        (u32::from(b0), 1)
    } else if b0 & 0xC0 == 0x80 {
        (
            u32::from(b0 & 0x3F) << 8 | u32::from(*b.get(1).unwrap_or(&0)),
            2,
        )
    } else {
        (
            u32::from(b0 & 0x1F) << 24
                | u32::from(*b.get(1).unwrap_or(&0)) << 16
                | u32::from(*b.get(2).unwrap_or(&0)) << 8
                | u32::from(*b.get(3).unwrap_or(&0)),
            4,
        )
    }
}
