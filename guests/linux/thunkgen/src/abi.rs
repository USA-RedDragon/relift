//! Data layout of one target ABI: sizes, alignments and member offsets of C
//! types, computed the way clang's Itanium record layout does for C on x86
//! System V. The guest is i386 and the host x86-64; they differ in `long`,
//! pointers, the in-structure alignment of 8-byte scalars and `long double`.
//! Tests compare every record against clang's own layout dump for both
//! targets.

use std::collections::BTreeMap;

use crate::Error;
use crate::model::{Api, Prim, Ty};

/// The data model of one target.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Abi {
    /// A name for messages and generated identifiers.
    pub name: &'static str,
    /// The clang target triple.
    pub triple: &'static str,
    /// Size of pointers, `long` and `size_t`.
    pub word: u64,
    /// Alignment of `long long` and `double` inside a structure.
    pub align8: u64,
    /// Size and alignment of `long double`.
    pub long_double: (u64, u64),
    /// Size and alignment of `va_list`.
    pub va_list: (u64, u64),
    /// True when `__int128` exists.
    pub int128: bool,
}

/// i386 System V (Linux).
pub const I386: Abi = Abi {
    name: "i386",
    triple: "x86-linux-gnu",
    word: 4,
    align8: 4,
    long_double: (12, 4),
    va_list: (4, 4),
    int128: false,
};

/// x86-64 System V (Linux).
pub const X86_64: Abi = Abi {
    name: "x86_64",
    triple: "x86_64-linux-gnu",
    word: 8,
    align8: 8,
    long_double: (16, 16),
    va_list: (24, 8),
    int128: true,
};

/// Size and alignment in bytes.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Layout {
    /// Size.
    pub size: u64,
    /// Alignment.
    pub align: u64,
}

/// Where one member lies.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Place {
    /// Offset in bits from the start of the record.
    pub bit: u64,
    /// Width in bits (the whole size for a member that is not a bitfield).
    pub bits: u64,
}

impl Place {
    /// The byte offset (of the byte holding the first bit).
    pub fn byte(&self) -> u64 {
        self.bit / 8
    }
}

/// A record's layout.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct RecordLayout {
    /// Size and alignment of the record.
    pub layout: Layout,
    /// One place per member, in member order.
    pub fields: Vec<Place>,
}

fn round(x: u64, a: u64) -> u64 {
    x.div_ceil(a) * a
}

/// Layouts of one interface under one ABI, memoized.
pub struct Layouts<'a> {
    /// The ABI.
    pub abi: Abi,
    /// The interface.
    pub api: &'a Api,
    memo: BTreeMap<usize, RecordLayout>,
}

impl<'a> Layouts<'a> {
    /// Starts an empty memo.
    pub fn new(abi: Abi, api: &'a Api) -> Layouts<'a> {
        Layouts {
            abi,
            api,
            memo: BTreeMap::new(),
        }
    }

    /// Size and alignment of an arithmetic type, alignment as a structure
    /// member.
    pub fn prim(&self, p: Prim) -> Result<Layout, Error> {
        let (size, align) = match p {
            Prim::Void => return Err(Error("void has no size".into())),
            Prim::Bool | Prim::Char | Prim::SChar | Prim::UChar => (1, 1),
            Prim::Short | Prim::UShort => (2, 2),
            Prim::Int | Prim::UInt | Prim::Float => (4, 4),
            Prim::Long | Prim::ULong => (self.abi.word, self.abi.word),
            Prim::LongLong | Prim::ULongLong | Prim::Double => (8, self.abi.align8),
            Prim::LongDouble => self.abi.long_double,
            Prim::Int128 | Prim::UInt128 => {
                if !self.abi.int128 {
                    return Err(Error(format!("{} has no __int128", self.abi.name)));
                }
                (16, 16)
            }
        };
        Ok(Layout { size, align })
    }

    /// Size and alignment of a type as a structure member.
    pub fn of(&mut self, t: &Ty) -> Result<Layout, Error> {
        match t {
            Ty::Prim(p) => self.prim(*p),
            Ty::Const(i) => self.of(i),
            Ty::Ptr(_) => Ok(Layout {
                size: self.abi.word,
                align: self.abi.word,
            }),
            Ty::Array(e, n) => {
                let l = self.of(e)?;
                Ok(Layout {
                    size: l.size * n.unwrap_or(0),
                    align: l.align,
                })
            }
            Ty::Record(i) => Ok(self.record(*i)?.layout),
            Ty::Enum(i) => self.prim(self.api.enums[*i].repr),
            Ty::Named(n) => match self.api.typedefs.get(n) {
                Some(t) => self.of(t),
                None if n == "__builtin_va_list" || n == "va_list" || n == "__gnuc_va_list" => {
                    Ok(self.va_list())
                }
                None => Err(Error(format!("unknown type name {n}"))),
            },
            Ty::VaList => Ok(self.va_list()),
            Ty::Func(_) => Err(Error("a function type has no size".into())),
            Ty::Other(s) => Err(Error(format!("type `{s}` has no layout"))),
        }
    }

    fn va_list(&self) -> Layout {
        Layout {
            size: self.abi.va_list.0,
            align: self.abi.va_list.1,
        }
    }

    /// The layout of record `i`.
    pub fn record(&mut self, i: usize) -> Result<RecordLayout, Error> {
        if let Some(l) = self.memo.get(&i) {
            return Ok(l.clone());
        }
        let r = &self.api.records[i];
        if !r.complete {
            return Err(Error(format!(
                "{} is incomplete",
                if r.spelling().is_empty() {
                    "an anonymous record".to_string()
                } else {
                    r.spelling()
                }
            )));
        }
        let (union, packed, attr) = (r.union, r.packed, r.align);
        let fields = r.fields.clone();
        let mut places = Vec::with_capacity(fields.len());
        let mut bit = 0u64;
        let mut size_bits = 0u64;
        let mut align = 1u64;
        for f in &fields {
            let l = self.of(&f.ty)?;
            let mut fa = if packed { 1 } else { l.align };
            if let Some(a) = f.align {
                fa = fa.max(a);
            }
            let start = if union { 0 } else { bit };
            match f.bits {
                Some(w) => {
                    let w = u64::from(w);
                    let unit = l.align * 8;
                    let pos = if w == 0 {
                        if packed { start } else { round(start, unit) }
                    } else if !packed && (start % unit) + w > l.size * 8 {
                        round(start, unit)
                    } else {
                        start
                    };
                    if !f.name.is_empty() {
                        align = align.max(fa);
                    }
                    places.push(Place { bit: pos, bits: w });
                    if union {
                        size_bits = size_bits.max(w);
                    } else {
                        bit = pos + w;
                    }
                }
                None => {
                    let pos = round(start, fa * 8);
                    align = align.max(fa);
                    places.push(Place {
                        bit: pos,
                        bits: l.size * 8,
                    });
                    if union {
                        size_bits = size_bits.max(l.size * 8);
                    } else {
                        bit = pos + l.size * 8;
                    }
                }
            }
        }
        if let Some(a) = attr {
            align = align.max(a);
        }
        let end = if union { size_bits } else { bit };
        let size = round(end.div_ceil(8), align);
        let rl = RecordLayout {
            layout: Layout { size, align },
            fields: places,
        };
        self.memo.insert(i, rl.clone());
        Ok(rl)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::model::{Field, Record};

    fn field(name: &str, ty: Ty, bits: Option<u32>) -> Field {
        Field {
            name: name.into(),
            ty,
            bits,
            align: None,
        }
    }

    #[test]
    fn i386_aligns_8_byte_members_to_4() {
        let mut api = Api::default();
        api.records.push(Record {
            tag: "s".into(),
            typedef: String::new(),
            union: false,
            complete: true,
            packed: false,
            align: None,
            fields: vec![
                field("c", Ty::Prim(Prim::Char), None),
                field("d", Ty::Prim(Prim::Double), None),
                field("l", Ty::Prim(Prim::Long), None),
                field("ld", Ty::Prim(Prim::LongDouble), None),
                field("b", Ty::Prim(Prim::UInt), Some(3)),
            ],
        });
        let g = Layouts::new(I386, &api).record(0).unwrap();
        assert_eq!(g.layout, Layout { size: 32, align: 4 });
        let offs: Vec<u64> = g.fields.iter().map(|p| p.bit / 8).collect();
        assert_eq!(offs, [0, 4, 12, 16, 28]);
        let h = Layouts::new(X86_64, &api).record(0).unwrap();
        assert_eq!(
            h.layout,
            Layout {
                size: 64,
                align: 16
            }
        );
        let offs: Vec<u64> = h.fields.iter().map(|p| p.bit / 8).collect();
        assert_eq!(offs, [0, 8, 16, 32, 48]);
    }
}
