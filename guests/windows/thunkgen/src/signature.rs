//! ABI signatures in the Win32 ImplMap, independent of the legacy callback output.

use std::collections::{BTreeMap, BTreeSet};
use std::fmt::{self, Write as _};

use crate::{Error, Kind, Win32, decode_compressed, tbl};

/// A checked fixed prefix, not a complete layout when a variadic tail remains.
#[derive(Debug, PartialEq, Eq)]
pub struct Call<'a> {
    /// Encoded return type.
    pub result: &'a str,
    /// Semicolon-separated fixed argument types.
    pub arguments: &'a str,
    /// None for fixed exports, otherwise the number of caller-supplied extras.
    pub untyped_tail: Option<usize>,
}

/// Looks up a call in a generated table, rejecting unknown or unsupported exports
/// and inconsistent arities. Only the DLL name is case-insensitive.
pub fn lookup<'a>(table: &'a str, dll: &str, export: &str, argc: usize) -> Option<Call<'a>> {
    let mut row = table.lines().skip(2).find_map(|line| {
        let mut columns = line.split('\t');
        (columns.next()?.eq_ignore_ascii_case(dll) && columns.next()? == export).then_some(columns)
    })?;
    let kind = row.next()?;
    let fixed = row.next()?.parse::<usize>().ok()?;
    let untyped_tail = match kind {
        "fixed" if argc == fixed => None,
        "variadic" => Some(argc.checked_sub(fixed)?),
        _ => return None,
    };
    Some(Call {
        result: row.next()?,
        arguments: row.next()?,
        untyped_tail,
    })
}

#[derive(Clone, Debug, PartialEq, Eq)]
enum Type {
    Void,
    Integer(u32),
    Float(u32),
    Pointer,
    Delegate,
    Aggregate {
        size: u32,
        align: u32,
        fields: Vec<(u32, Self)>,
    },
    Array {
        count: u32,
        element: Box<Self>,
    },
}

impl Type {
    fn layout(&self) -> (u32, u32) {
        match self {
            Self::Void => (0, 1),
            Self::Integer(n) | Self::Float(n) => (*n, *n),
            Self::Pointer | Self::Delegate => (8, 8),
            Self::Aggregate { size, align, .. } => (*size, *align),
            Self::Array { count, element } => (count * element.layout().0, element.layout().1),
        }
    }
}

impl fmt::Display for Type {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Void => f.write_str("void"),
            Self::Integer(n) => write!(f, "i{n}"),
            Self::Float(n) => write!(f, "f{n}"),
            Self::Pointer => f.write_str("ptr8"),
            Self::Delegate => f.write_str("fn8"),
            Self::Aggregate {
                size,
                align,
                fields,
            } => {
                write!(f, "s{size}/{align}{{")?;
                for (i, (offset, ty)) in fields.iter().enumerate() {
                    if i != 0 {
                        f.write_char(',')?;
                    }
                    write!(f, "{offset}:{ty}")?;
                }
                f.write_char('}')
            }
            Self::Array { count, element } => write!(f, "a{count}[{element}]"),
        }
    }
}

#[derive(Clone, Debug, PartialEq, Eq)]
enum DecodeError {
    Invalid(String),
    Unsupported(String),
}

fn invalid(message: impl Into<String>) -> DecodeError {
    DecodeError::Invalid(message.into())
}

struct Blob<'a>(&'a [u8]);

impl Blob<'_> {
    fn byte(&mut self) -> Result<u8, DecodeError> {
        let (&head, tail) = self
            .0
            .split_first()
            .ok_or_else(|| invalid("truncated signature"))?;
        self.0 = tail;
        Ok(head)
    }

    fn uint(&mut self) -> Result<u32, DecodeError> {
        let (value, n) = decode_compressed(self.0);
        if n == 0 || self.0.first().is_none_or(|b| *b >= 0xe0) {
            return Err(invalid("invalid compressed integer"));
        }
        self.0 = self
            .0
            .get(n..)
            .ok_or_else(|| invalid("truncated compressed integer"))?;
        Ok(value)
    }
}

#[derive(Debug, PartialEq, Eq)]
struct Signature {
    result: Type,
    args: Vec<Type>,
    variadic: bool,
}

struct Decoder<'a> {
    win: &'a Win32,
    typedefs: BTreeSet<u32>,
    arch: BTreeMap<u32, u32>,
    shared_types: BTreeMap<(String, String), Option<u32>>,
    sizes: BTreeMap<u32, u32>,
    active: BTreeSet<u32>,
    finished: BTreeMap<u32, Type>,
}

impl<'a> Decoder<'a> {
    fn new(win: &'a Win32) -> Self {
        let mut typedefs = BTreeSet::new();
        let mut arch = BTreeMap::new();
        let md = &win.md;
        for r in 1..=md.rows(tbl::CUSTOM_ATTRIBUTE) {
            let parent = md.col(tbl::CUSTOM_ATTRIBUTE, r, 0);
            let ctor = md.col(tbl::CUSTOM_ATTRIBUTE, r, 1);
            if !matches!(parent & 31, 0 | 1 | 3) || ctor & 7 != 3 {
                continue;
            }
            let owner = md.col(tbl::MEMBER_REF, ctor >> 3, 0);
            let coded = match owner & 7 {
                0 => (owner >> 3) << 2,
                1 => ((owner >> 3) << 2) | 1,
                _ => continue,
            };
            let (namespace, name) = win.type_name(coded);
            if namespace != "Windows.Win32.Metadata" {
                continue;
            }
            match name.as_str() {
                "NativeTypedefAttribute" if parent & 31 == 3 => {
                    typedefs.insert(parent >> 5);
                }
                "SupportedArchitectureAttribute" => {
                    let blob = md.blob(md.col(tbl::CUSTOM_ATTRIBUTE, r, 2));
                    let mask = match blob {
                        [1, 0, a, b, c, d, 0, 0] => u32::from_le_bytes([*a, *b, *c, *d]),
                        _ => 0,
                    };
                    arch.entry(parent)
                        .and_modify(|old| *old &= mask)
                        .or_insert(mask);
                }
                _ => {}
            }
        }
        let mut shared_types = BTreeMap::new();
        for r in 1..=md.rows(tbl::TYPE_DEF) {
            let key = win.type_name(r << 2);
            let common = shared_arch(arch.get(&((r << 5) | 3)).copied());
            let value = shared_types.entry(key).or_insert(None);
            if common {
                *value = match *value {
                    None => Some(r),
                    Some(_) => Some(0),
                };
            }
        }
        let sizes = (1..=md.rows(tbl::CLASS_LAYOUT))
            .map(|r| {
                (
                    md.col(tbl::CLASS_LAYOUT, r, 2),
                    md.col(tbl::CLASS_LAYOUT, r, 1),
                )
            })
            .collect();
        Self {
            win,
            typedefs,
            arch,
            shared_types,
            sizes,
            active: BTreeSet::new(),
            finished: BTreeMap::new(),
        }
    }

    fn method(&mut self, blob: &mut Blob<'_>) -> Result<Signature, DecodeError> {
        let convention = blob.byte()?;
        if convention & 0x70 != 0 {
            return Err(DecodeError::Unsupported(format!(
                "method convention {convention:#04x}"
            )));
        }
        let count = blob.uint()?;
        let result = self.ty(blob, true)?;
        let args = (0..count)
            .map(|_| self.ty(blob, true))
            .collect::<Result<Vec<_>, _>>()?;
        if args.contains(&Type::Void) {
            return Err(invalid("void argument"));
        }
        Ok(Signature {
            result,
            args,
            variadic: convention & 15 == 5,
        })
    }

    fn ty(&mut self, blob: &mut Blob<'_>, layout: bool) -> Result<Type, DecodeError> {
        Ok(match blob.byte()? {
            0x01 => Type::Void,
            0x02 | 0x04 | 0x05 => Type::Integer(1),
            0x03 | 0x06 | 0x07 => Type::Integer(2),
            0x08 | 0x09 => Type::Integer(4),
            0x0a | 0x0b | 0x18 | 0x19 => Type::Integer(8),
            0x0c => Type::Float(4),
            0x0d => Type::Float(8),
            0x0f | 0x10 | 0x1d => {
                self.ty(blob, false)?;
                Type::Pointer
            }
            code @ (0x11 | 0x12) => {
                let coded = blob.uint()?;
                if layout {
                    self.named(coded, code == 0x12)?
                } else {
                    Type::Pointer
                }
            }
            0x14 => {
                let element = Box::new(self.ty(blob, layout)?);
                let rank = blob.uint()?;
                let sizes = blob.uint()?;
                let mut count = 1u32;
                for _ in 0..sizes {
                    count = count
                        .checked_mul(blob.uint()?)
                        .ok_or_else(|| invalid("array element count overflow"))?;
                }
                let lower = blob.uint()?;
                for _ in 0..lower {
                    blob.uint()?;
                }
                if layout && (sizes != rank || count == 0) {
                    return Err(DecodeError::Unsupported(
                        "array without fixed dimensions".into(),
                    ));
                }
                count
                    .checked_mul(element.layout().0)
                    .ok_or_else(|| invalid("array byte size overflow"))?;
                Type::Array { count, element }
            }
            0x1b => {
                self.method(blob)?;
                Type::Delegate
            }
            0x1f | 0x20 => {
                blob.uint()?;
                self.ty(blob, layout)?
            }
            code @ (0x0e | 0x1c) if layout => {
                return Err(DecodeError::Unsupported(format!(
                    "managed element {code:#04x}"
                )));
            }
            0x0e | 0x1c => Type::Pointer,
            code => return Err(DecodeError::Unsupported(format!("element {code:#04x}"))),
        })
    }

    fn named(&mut self, coded: u32, class: bool) -> Result<Type, DecodeError> {
        let row = coded >> 2;
        let table = match coded & 3 {
            0 => tbl::TYPE_DEF,
            1 => tbl::TYPE_REF,
            _ => {
                return Err(invalid(format!(
                    "unrecognized by-value type token {coded:#x}"
                )));
            }
        };
        if row == 0 || row > self.win.md.rows(table) {
            return Err(invalid(format!(
                "unrecognized by-value type token {coded:#x}"
            )));
        }
        let (namespace, name) = self.win.type_name(coded);
        if namespace == "System" && name == "Guid" {
            return Ok(Type::Aggregate {
                size: 16,
                align: 4,
                fields: vec![
                    (0, Type::Integer(4)),
                    (4, Type::Integer(2)),
                    (6, Type::Integer(2)),
                    (
                        8,
                        Type::Array {
                            count: 8,
                            element: Box::new(Type::Integer(1)),
                        },
                    ),
                ],
            });
        }
        let unknown = || {
            invalid(format!(
                "unrecognized by-value type {namespace}.{name} (token {coded:#x})"
            ))
        };
        let row = match coded & 3 {
            0 if coded >> 2 != 0 && (coded >> 2) <= self.win.md.rows(tbl::TYPE_DEF) => {
                let row = coded >> 2;
                if !shared_arch(self.arch.get(&((row << 5) | 3)).copied()) {
                    return Err(DecodeError::Unsupported(format!(
                        "architecture-specific type {namespace}.{name}"
                    )));
                }
                row
            }
            1 => match self.shared_types.get(&(namespace.clone(), name.clone())) {
                Some(Some(row)) if *row != 0 => *row,
                Some(_) => {
                    return Err(DecodeError::Unsupported(format!(
                        "no unique shared type {namespace}.{name}"
                    )));
                }
                None => return Err(unknown()),
            },
            _ => return Err(unknown()),
        };
        match self.win.kinds.get(row as usize) {
            Some(Kind::Delegate) => Ok(Type::Delegate),
            Some(Kind::Enum | Kind::Struct) => self.defined(row),
            Some(Kind::Other) if class && self.win.md.col(tbl::TYPE_DEF, row, 0) & 0x20 != 0 => {
                Ok(Type::Pointer)
            }
            _ => Err(unknown()),
        }
    }

    fn defined(&mut self, row: u32) -> Result<Type, DecodeError> {
        if let Some(ty) = self.finished.get(&row) {
            return Ok(ty.clone());
        }
        if !self.active.insert(row) {
            return Err(invalid("recursive by-value layout"));
        }
        let result = self.fields(row);
        self.active.remove(&row);
        if let Ok(ty) = &result {
            self.finished.insert(row, ty.clone());
        }
        result
    }

    fn fields(&mut self, row: u32) -> Result<Type, DecodeError> {
        let md = &self.win.md;
        let (start, end) = md.list(tbl::TYPE_DEF, row, 4, tbl::FIELD);
        let style = md.col(tbl::TYPE_DEF, row, 0) & 0x18;
        let pack = self.win.pack(row);
        let mut size = 0u32;
        let mut align = 1;
        let mut fields = Vec::new();
        for field in start..end {
            if md.col(tbl::FIELD, field, 0) & 0x50 != 0 {
                continue;
            }
            if !shared_arch(self.arch.get(&((field << 5) | 1)).copied()) {
                return Err(DecodeError::Unsupported(format!(
                    "architecture-specific layout for {}",
                    md.str_col(tbl::TYPE_DEF, row, 1)
                )));
            }
            let data = md.blob(md.col(tbl::FIELD, field, 2));
            let mut blob = Blob(data);
            if blob.byte()? != 0x06 {
                return Err(invalid("invalid field signature"));
            }
            let ty = self.ty(&mut blob, true)?;
            if !blob.0.is_empty() || ty == Type::Void {
                return Err(invalid("invalid field type"));
            }
            let (width, natural) = ty.layout();
            let field_align = if pack == 0 {
                natural
            } else {
                natural.min(pack)
            };
            let offset = if style == 0x10 {
                *self
                    .win
                    .offsets
                    .get(&field)
                    .ok_or_else(|| invalid("missing explicit field offset"))?
            } else {
                aligned(size, field_align)?
            };
            size = size.max(
                offset
                    .checked_add(width)
                    .ok_or_else(|| invalid("field size overflow"))?,
            );
            align = align.max(field_align);
            fields.push((offset, ty));
        }
        if self.win.kinds[row as usize] == Kind::Enum || self.typedefs.contains(&row) {
            let [(_, ty)] = fields.as_slice() else {
                return Err(invalid("enum or native typedef has multiple or no fields"));
            };
            return Ok(ty.clone());
        }
        if !matches!(style, 8 | 16) || fields.is_empty() {
            return Err(DecodeError::Unsupported(format!(
                "no native layout for {}",
                md.str_col(tbl::TYPE_DEF, row, 1)
            )));
        }
        size = aligned(size.max(self.sizes.get(&row).copied().unwrap_or(0)), align)?;
        Ok(Type::Aggregate {
            size,
            align,
            fields,
        })
    }
}

fn shared_arch(mask: Option<u32>) -> bool {
    const X64_ARM64: u32 = 2 | 4;
    mask.is_none_or(|value| value & X64_ARM64 == X64_ARM64)
}

fn aligned(value: u32, align: u32) -> Result<u32, DecodeError> {
    if !align.is_power_of_two() {
        return Err(invalid("invalid alignment"));
    }
    value
        .checked_next_multiple_of(align)
        .ok_or_else(|| invalid("layout size overflow"))
}

#[derive(Debug, PartialEq, Eq)]
struct Entry {
    abi: Result<Signature, String>,
    callbacks: Vec<String>,
}

impl Entry {
    fn render(&self, out: &mut String) {
        match &self.abi {
            Ok(s) => {
                let _ = write!(
                    out,
                    "{}\t{}\t{}\t",
                    if s.variadic { "variadic" } else { "fixed" },
                    s.args.len(),
                    s.result
                );
                for (i, arg) in s.args.iter().enumerate() {
                    if i != 0 {
                        out.push(';');
                    }
                    let _ = write!(out, "{arg}");
                }
            }
            Err(reason) => {
                let _ = write!(out, "unsupported\t\t\t{reason}");
            }
        }
        out.push('\t');
        if self.callbacks.is_empty() {
            out.push('-');
        } else {
            out.push_str(&self.callbacks.join(" "));
        }
        out.push('\n');
    }
}

/// Generates a sorted DLL-and-export keyed ABI table. Byte sizes, alignments and
/// member offsets describe native 64-bit layouts; an absent key is unknown.
///
/// # Errors
/// An invalid signature or unrecognized by-value type names the DLL and export.
pub fn table(win: &Win32, source: &str) -> Result<String, Error> {
    let md = &win.md;
    let mut decoder = Decoder::new(win);
    let mut entries = BTreeMap::new();
    let mut arch_only = BTreeSet::new();
    for r in 1..=md.rows(tbl::IMPL_MAP) {
        let forwarded = md.col(tbl::IMPL_MAP, r, 1);
        if forwarded & 1 == 0 {
            continue;
        }
        let m = forwarded >> 1;
        let name = md.str_col(tbl::IMPL_MAP, r, 2);
        let dll = md
            .str_col(tbl::MODULE_REF, md.col(tbl::IMPL_MAP, r, 3), 0)
            .to_ascii_lowercase();
        if !shared_arch(decoder.arch.get(&(m << 5)).copied()) {
            arch_only.insert((dll, name));
            continue;
        }
        let mut blob = Blob(md.blob(md.col(tbl::METHOD_DEF, m, 4)));
        let abi = match decoder.method(&mut blob) {
            Ok(sig) if blob.0.is_empty() => Ok(sig),
            Ok(_) => Err("trailing signature elements".into()),
            Err(DecodeError::Invalid(reason)) => {
                return Err(Error(format!("{dll}!{name}: {reason}")));
            }
            Err(DecodeError::Unsupported(reason)) => Err(reason),
        };
        let entry = Entry {
            abi,
            callbacks: win.method_callbacks(m).into_iter().collect(),
        };
        match entries.entry((dll, name)) {
            std::collections::btree_map::Entry::Vacant(slot) => {
                slot.insert(entry);
            }
            std::collections::btree_map::Entry::Occupied(mut slot) if slot.get() != &entry => {
                let prev = slot.get_mut();
                prev.abi = Err("conflicting metadata signatures".into());
                prev.callbacks.clear();
            }
            _ => {}
        }
    }
    for key in arch_only {
        entries.entry(key).or_insert_with(|| Entry {
            abi: Err("architecture-specific export".into()),
            callbacks: Vec::new(),
        });
    }
    let mut out =
        format!("# {source}\ndll\texport\tkind\targc\tresult\targuments_or_reason\tcallbacks\n");
    for ((dll, name), entry) in entries {
        let _ = write!(out, "{dll}\t{name}\t");
        entry.render(&mut out);
    }
    Ok(out)
}
