//! DEX files as relift reads them.
//!
//! Everything the lifter depends on for safety is read and range-checked
//! here from the raw bytes: header, strings (MUTF-8), id tables, class
//! definitions, class data, code items, tries, catch handlers, debug info
//! (line tables), method handles and call sites. Only little-endian files of
//! versions 035 to 041 are accepted. No DEX crate is used: both `dex` 0.5.0
//! and `dexparser` 0.6.2 fail `cargo deny` (lru use-after-free, unmaintained
//! memmap and failure).

use std::collections::HashMap;
use std::fmt;

const NO_INDEX: u32 = 0xffff_ffff;
const HEADER_SIZE: usize = 0x70;
const ENDIAN_TAG: u32 = 0x1234_5678;

/// Failure to read a DEX file, with the byte offset where it is known.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum DexError {
    /// The file ends before `needed` bytes at `offset`.
    Truncated { offset: usize, needed: usize },
    /// The magic is not `dex\n0NN\0`.
    BadMagic,
    /// A DEX version this reader does not handle.
    UnsupportedVersion(u32),
    /// The header declares a big-endian or unknown byte order.
    UnsupportedEndian(u32),
    /// The header's adler32 differs from the file's.
    BadChecksum { expected: u32, actual: u32 },
    /// A header field is inconsistent with the file.
    BadHeader { offset: usize, what: &'static str },
    /// An index is not below the size of the table it points into.
    IndexOutOfRange {
        offset: usize,
        what: &'static str,
        index: u32,
        limit: u32,
    },
    /// An offset points outside the file.
    OffsetOutOfRange {
        offset: usize,
        what: &'static str,
        target: u64,
    },
    /// A LEB128 value does not fit or is unterminated.
    BadLeb128 { offset: usize },
    /// `ins_size` exceeds `registers_size`.
    InsExceedsRegisters {
        offset: usize,
        registers: u16,
        ins: u16,
    },
    /// A try range does not lie within the instructions, or tries overlap.
    BadTry {
        offset: usize,
        start: u32,
        count: u16,
        insns: u32,
    },
    /// A try's handler offset does not start a handler in the handler list.
    BadHandlerOffset { offset: usize, handler_off: u16 },
    /// A handler address is not below the instruction count.
    HandlerAddrOutOfRange {
        offset: usize,
        addr: u32,
        insns: u32,
    },
    /// The debug info program is malformed.
    BadDebugInfo { offset: usize, what: &'static str },
    /// Two class definitions share a descriptor.
    DuplicateClass {
        descriptor: String,
        first: usize,
        second: usize,
    },
    /// A multidex member is not named `classes.dex` or `classesN.dex`.
    BadDexName(String),
    /// Two multidex members share a position.
    DuplicateDexName(String),
    /// A call site element this reader does not decode.
    Unsupported { offset: usize, what: &'static str },
    /// A string is not valid modified UTF-8.
    BadString { offset: usize },
}

impl fmt::Display for DexError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Truncated { offset, needed } => {
                write!(f, "dex truncated: {needed} bytes needed at {offset:#x}")
            }
            Self::BadMagic => write!(f, "not a dex file (bad magic)"),
            Self::UnsupportedVersion(v) => write!(f, "unsupported dex version {v:03}"),
            Self::UnsupportedEndian(t) => write!(f, "unsupported dex endian tag {t:#010x}"),
            Self::BadChecksum { expected, actual } => write!(
                f,
                "dex checksum mismatch: header {expected:#010x}, computed {actual:#010x}"
            ),
            Self::BadHeader { offset, what } => write!(f, "bad dex header at {offset:#x}: {what}"),
            Self::IndexOutOfRange {
                offset,
                what,
                index,
                limit,
            } => write!(f, "{what} index {index} >= {limit} at {offset:#x}"),
            Self::OffsetOutOfRange {
                offset,
                what,
                target,
            } => write!(
                f,
                "{what} offset {target:#x} outside the file at {offset:#x}"
            ),
            Self::BadLeb128 { offset } => write!(f, "bad LEB128 at {offset:#x}"),
            Self::InsExceedsRegisters {
                offset,
                registers,
                ins,
            } => write!(
                f,
                "ins_size {ins} > registers_size {registers} at {offset:#x}"
            ),
            Self::BadTry {
                offset,
                start,
                count,
                insns,
            } => write!(
                f,
                "try {start}+{count} outside {insns} code units at {offset:#x}"
            ),
            Self::BadHandlerOffset {
                offset,
                handler_off,
            } => write!(f, "try handler offset {handler_off} invalid at {offset:#x}"),
            Self::HandlerAddrOutOfRange {
                offset,
                addr,
                insns,
            } => write!(
                f,
                "handler address {addr} >= {insns} code units at {offset:#x}"
            ),
            Self::BadDebugInfo { offset, what } => {
                write!(f, "bad debug info at {offset:#x}: {what}")
            }
            Self::DuplicateClass {
                descriptor,
                first,
                second,
            } => write!(
                f,
                "class {descriptor} defined in dex {first} and dex {second}"
            ),
            Self::BadDexName(n) => write!(f, "{n} is not classes.dex or classesN.dex"),
            Self::DuplicateDexName(n) => write!(f, "dex member {n} given twice"),
            Self::Unsupported { offset, what } => write!(f, "unsupported {what} at {offset:#x}"),
            Self::BadString { offset } => write!(f, "bad modified UTF-8 string at {offset:#x}"),
        }
    }
}

impl std::error::Error for DexError {}

/// Counts from the header.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Header {
    pub version: u32,
    pub checksum: u32,
    pub file_size: u32,
    pub string_ids: u32,
    pub type_ids: u32,
    pub proto_ids: u32,
    pub field_ids: u32,
    pub method_ids: u32,
    pub class_defs: u32,
}

/// A method prototype: shorty, return type and parameter descriptors.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Proto {
    pub shorty: String,
    pub return_type: String,
    pub params: Vec<String>,
}

impl Proto {
    /// The `(params)ret` form dexdump prints.
    pub fn descriptor(&self) -> String {
        format!("({}){}", self.params.concat(), self.return_type)
    }
}

/// One catch handler list: typed catches then an optional catch-all.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct CatchHandler {
    pub catches: Vec<(String, u32)>,
    pub catch_all: Option<u32>,
}

/// A try range in code units and its handler.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Try {
    pub start: u32,
    pub count: u16,
    pub handler: CatchHandler,
}

/// One row of the line table: the line in effect from `addr` on.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct LineEntry {
    pub addr: u32,
    pub line: u32,
}

/// A method body.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Code {
    pub offset: u32,
    pub registers: u16,
    pub ins: u16,
    pub outs: u16,
    pub insns: Vec<u16>,
    pub tries: Vec<Try>,
    pub lines: Vec<LineEntry>,
}

/// A field declared by a class.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Field {
    pub field_idx: u32,
    pub name: String,
    pub type_descriptor: String,
    pub access_flags: u32,
}

/// A method declared by a class.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Method {
    pub method_idx: u32,
    pub name: String,
    pub proto: Proto,
    pub access_flags: u32,
    pub code: Option<Code>,
}

/// A class definition with its members.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Class {
    pub descriptor: String,
    pub access_flags: u32,
    pub superclass: Option<String>,
    pub interfaces: Vec<String>,
    pub source_file: Option<String>,
    pub static_fields: Vec<Field>,
    pub instance_fields: Vec<Field>,
    pub direct_methods: Vec<Method>,
    pub virtual_methods: Vec<Method>,
    /// The initial values of the first static fields, in declaration
    /// order (`static_values_off`); fields past the end start as zero.
    pub static_values: Vec<CallSiteArg>,
}

/// A `field_id_item`: the declaring class, name and type descriptors.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct FieldRef {
    pub class: String,
    pub name: String,
    pub type_descriptor: String,
}

/// A `method_id_item`: the class descriptor, name and prototype.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct MethodRef {
    pub class: String,
    pub name: String,
    pub proto: Proto,
}

impl Class {
    /// Direct then virtual methods.
    pub fn methods(&self) -> impl Iterator<Item = &Method> {
        self.direct_methods.iter().chain(&self.virtual_methods)
    }
}

/// The target of a method handle.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum HandleTarget {
    Field(u32),
    Method(u32),
}

/// A method_handle_item (DEX 038 and later).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct MethodHandle {
    pub kind: u16,
    pub target: HandleTarget,
}

/// One encoded value of a call site's linkage array or of a class's
/// static values.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum CallSiteArg {
    Int(i64),
    Float(u32),
    Double(u64),
    MethodHandle(u32),
    MethodType(u32),
    String(String),
    Type(u32),
    Field(u32),
    Method(u32),
    Enum(u32),
    Null,
    Bool(bool),
    Array(Vec<CallSiteArg>),
}

/// A call_site_item (DEX 038 and later): the linkage array.
#[derive(Debug, Clone, PartialEq)]
pub struct CallSite {
    pub offset: u32,
    pub args: Vec<CallSiteArg>,
}

/// One parsed DEX file.
#[derive(Debug, Clone, PartialEq)]
pub struct DexFile {
    pub header: Header,
    pub strings: Vec<String>,
    /// The type descriptors, by `type_idx`.
    pub types: Vec<String>,
    /// The field references, by `field_idx`.
    pub field_refs: Vec<FieldRef>,
    /// The method references, by `method_idx`.
    pub method_refs: Vec<MethodRef>,
    pub classes: Vec<Class>,
    pub method_handles: Vec<MethodHandle>,
    pub call_sites: Vec<CallSite>,
}

struct Raw<'a>(&'a [u8]);

impl Raw<'_> {
    fn slice(&self, offset: usize, len: usize) -> Result<&[u8], DexError> {
        offset
            .checked_add(len)
            .and_then(|end| self.0.get(offset..end))
            .ok_or(DexError::Truncated {
                offset,
                needed: len,
            })
    }

    fn u8(&self, offset: usize) -> Result<u8, DexError> {
        Ok(self.slice(offset, 1)?[0])
    }

    fn u16(&self, offset: usize) -> Result<u16, DexError> {
        let b = self.slice(offset, 2)?;
        Ok(u16::from_le_bytes([b[0], b[1]]))
    }

    fn u32(&self, offset: usize) -> Result<u32, DexError> {
        let b = self.slice(offset, 4)?;
        Ok(u32::from_le_bytes([b[0], b[1], b[2], b[3]]))
    }

    fn uleb(&self, pos: &mut usize) -> Result<u32, DexError> {
        let start = *pos;
        let mut value = 0u64;
        for i in 0..5 {
            let b = self
                .u8(*pos)
                .map_err(|_| DexError::BadLeb128 { offset: start })?;
            *pos += 1;
            value |= u64::from(b & 0x7f) << (7 * i);
            if b & 0x80 == 0 {
                return u32::try_from(value).map_err(|_| DexError::BadLeb128 { offset: start });
            }
        }
        Err(DexError::BadLeb128 { offset: start })
    }

    fn sleb(&self, pos: &mut usize) -> Result<i32, DexError> {
        let start = *pos;
        let mut value = 0i64;
        for i in 0..5 {
            let b = self
                .u8(*pos)
                .map_err(|_| DexError::BadLeb128 { offset: start })?;
            *pos += 1;
            value |= i64::from(b & 0x7f) << (7 * i);
            if b & 0x80 == 0 {
                let shift = 7 * (i + 1);
                if shift < 64 && b & 0x40 != 0 {
                    value |= -1i64 << shift;
                }
                return i32::try_from(value).map_err(|_| DexError::BadLeb128 { offset: start });
            }
        }
        Err(DexError::BadLeb128 { offset: start })
    }
}

fn decode_mutf8(bytes: &[u8], units: usize, at: usize) -> Result<String, DexError> {
    let bad = DexError::BadString { offset: at };
    let mut out: Vec<u16> = Vec::with_capacity(units.min(bytes.len()));
    let mut i = 0;
    while i < bytes.len() {
        let b = bytes[i];
        let cont = |k: usize| -> Result<u16, DexError> {
            match bytes.get(i + k) {
                Some(c) if c & 0xc0 == 0x80 => Ok(u16::from(c & 0x3f)),
                _ => Err(DexError::BadString { offset: at + i }),
            }
        };
        if b < 0x80 {
            out.push(u16::from(b));
            i += 1;
        } else if b & 0xe0 == 0xc0 {
            out.push((u16::from(b & 0x1f) << 6) | cont(1)?);
            i += 2;
        } else if b & 0xf0 == 0xe0 {
            out.push((u16::from(b & 0x0f) << 12) | (cont(1)? << 6) | cont(2)?);
            i += 3;
        } else {
            return Err(bad);
        }
    }
    if out.len() != units {
        return Err(bad);
    }
    String::from_utf16(&out).map_err(|_| bad)
}

type ClassMembers = (Vec<Field>, Vec<Field>, Vec<Method>, Vec<Method>);

struct Tables {
    string_ids: (usize, u32),
    type_ids: (usize, u32),
    proto_ids: (usize, u32),
    field_ids: (usize, u32),
    method_ids: (usize, u32),
    class_defs: (usize, u32),
}

struct Reader<'a> {
    raw: Raw<'a>,
    t: Tables,
}

fn check_index(offset: usize, what: &'static str, index: u32, limit: u32) -> Result<(), DexError> {
    if index < limit {
        Ok(())
    } else {
        Err(DexError::IndexOutOfRange {
            offset,
            what,
            index,
            limit,
        })
    }
}

impl<'a> Reader<'a> {
    fn check_file_offset(
        &self,
        offset: usize,
        what: &'static str,
        target: u32,
    ) -> Result<(), DexError> {
        if (target as usize) < self.raw.0.len() {
            Ok(())
        } else {
            Err(DexError::OffsetOutOfRange {
                offset,
                what,
                target: u64::from(target),
            })
        }
    }

    fn string(&self, at: usize, what: &'static str, idx: u32) -> Result<String, DexError> {
        check_index(at, what, idx, self.t.string_ids.1)?;
        let entry = self.t.string_ids.0 + idx as usize * 4;
        let data = self.raw.u32(entry)?;
        self.check_file_offset(entry, "string_data", data)?;
        let mut pos = data as usize;
        let units = self.raw.uleb(&mut pos)? as usize;
        let start = pos;
        let rest = self.raw.0.get(start..).unwrap_or(&[]);
        let len = rest
            .iter()
            .position(|b| *b == 0)
            .ok_or(DexError::Truncated {
                offset: start,
                needed: 1,
            })?;
        decode_mutf8(&rest[..len], units, start)
    }

    fn type_desc(&self, at: usize, what: &'static str, idx: u32) -> Result<String, DexError> {
        check_index(at, what, idx, self.t.type_ids.1)?;
        let entry = self.t.type_ids.0 + idx as usize * 4;
        let sidx = self.raw.u32(entry)?;
        self.string(entry, "type descriptor string", sidx)
    }

    fn type_list(&self, at: usize, off: u32) -> Result<Vec<String>, DexError> {
        if off == 0 {
            return Ok(Vec::new());
        }
        self.check_file_offset(at, "type_list", off)?;
        let base = off as usize;
        let n = self.raw.u32(base)? as usize;
        self.raw.slice(base + 4, n.saturating_mul(2))?;
        (0..n)
            .map(|i| {
                let p = base + 4 + i * 2;
                let t = u32::from(self.raw.u16(p)?);
                self.type_desc(p, "type_list type", t)
            })
            .collect()
    }

    fn proto(&self, at: usize, idx: u32) -> Result<Proto, DexError> {
        check_index(at, "proto", idx, self.t.proto_ids.1)?;
        let e = self.t.proto_ids.0 + idx as usize * 12;
        let shorty = self.string(e, "proto shorty", self.raw.u32(e)?)?;
        let return_type = self.type_desc(e + 4, "proto return", self.raw.u32(e + 4)?)?;
        let params = self.type_list(e + 8, self.raw.u32(e + 8)?)?;
        Ok(Proto {
            shorty,
            return_type,
            params,
        })
    }

    fn field(&self, idx: u32, access_flags: u32) -> Result<Field, DexError> {
        let e = self.t.field_ids.0 + idx as usize * 8;
        self.type_desc(e, "field class", u32::from(self.raw.u16(e)?))?;
        let type_descriptor =
            self.type_desc(e + 2, "field type", u32::from(self.raw.u16(e + 2)?))?;
        let name = self.string(e + 4, "field name", self.raw.u32(e + 4)?)?;
        Ok(Field {
            field_idx: idx,
            name,
            type_descriptor,
            access_flags,
        })
    }

    fn method(&self, idx: u32, access_flags: u32, code_off: u32) -> Result<Method, DexError> {
        let e = self.t.method_ids.0 + idx as usize * 8;
        self.type_desc(e, "method class", u32::from(self.raw.u16(e)?))?;
        let proto = self.proto(e + 2, u32::from(self.raw.u16(e + 2)?))?;
        let name = self.string(e + 4, "method name", self.raw.u32(e + 4)?)?;
        let code = if code_off == 0 {
            None
        } else {
            Some(self.code(code_off)?)
        };
        Ok(Method {
            method_idx: idx,
            name,
            proto,
            access_flags,
            code,
        })
    }

    fn code(&self, off: u32) -> Result<Code, DexError> {
        let base = off as usize;
        self.raw.slice(base, 16)?;
        let registers = self.raw.u16(base)?;
        let ins = self.raw.u16(base + 2)?;
        let outs = self.raw.u16(base + 4)?;
        let tries_size = self.raw.u16(base + 6)? as usize;
        let debug_off = self.raw.u32(base + 8)?;
        let insns_size = self.raw.u32(base + 12)?;
        if ins > registers {
            return Err(DexError::InsExceedsRegisters {
                offset: base,
                registers,
                ins,
            });
        }
        let insns_len = insns_size as usize;
        let insns_bytes = self.raw.slice(base + 16, insns_len.saturating_mul(2))?;
        let (pairs, _) = insns_bytes.as_chunks::<2>();
        let insns: Vec<u16> = pairs.iter().map(|c| u16::from_le_bytes(*c)).collect();
        let mut tries = Vec::new();
        if tries_size != 0 {
            let pad = if insns_len % 2 == 1 { 2 } else { 0 };
            let tries_at = base + 16 + insns_len * 2 + pad;
            self.raw.slice(tries_at, tries_size * 8)?;
            let list_at = tries_at + tries_size * 8;
            let mut pos = list_at;
            let handler_count = self.raw.uleb(&mut pos)? as usize;
            self.raw.slice(pos, handler_count)?;
            let mut handlers: HashMap<usize, CatchHandler> = HashMap::new();
            for _ in 0..handler_count {
                let rel = pos - list_at;
                let h = self.catch_handler(&mut pos, insns_size)?;
                handlers.insert(rel, h);
            }
            let mut prev_end = 0u64;
            for i in 0..tries_size {
                let t = tries_at + i * 8;
                let start = self.raw.u32(t)?;
                let count = self.raw.u16(t + 4)?;
                let handler_off = self.raw.u16(t + 6)?;
                let end = u64::from(start) + u64::from(count);
                if end > u64::from(insns_size) || u64::from(start) < prev_end {
                    return Err(DexError::BadTry {
                        offset: t,
                        start,
                        count,
                        insns: insns_size,
                    });
                }
                prev_end = end;
                let handler = handlers.get(&(handler_off as usize)).cloned().ok_or(
                    DexError::BadHandlerOffset {
                        offset: t + 6,
                        handler_off,
                    },
                )?;
                tries.push(Try {
                    start,
                    count,
                    handler,
                });
            }
        }
        let lines = if debug_off == 0 {
            Vec::new()
        } else {
            self.check_file_offset(base + 8, "debug_info", debug_off)?;
            self.debug_lines(debug_off as usize)?
        };
        Ok(Code {
            offset: off,
            registers,
            ins,
            outs,
            insns,
            tries,
            lines,
        })
    }

    fn catch_handler(&self, pos: &mut usize, insns: u32) -> Result<CatchHandler, DexError> {
        let size = self.raw.sleb(pos)?;
        let n = size.unsigned_abs() as usize;
        self.raw.slice(*pos, n.saturating_mul(2))?;
        let mut catches = Vec::with_capacity(n);
        for _ in 0..n {
            let at = *pos;
            let ty = self.raw.uleb(pos)?;
            let addr = self.raw.uleb(pos)?;
            if addr >= insns {
                return Err(DexError::HandlerAddrOutOfRange {
                    offset: at,
                    addr,
                    insns,
                });
            }
            catches.push((self.type_desc(at, "catch type", ty)?, addr));
        }
        let catch_all = if size <= 0 {
            let at = *pos;
            let addr = self.raw.uleb(pos)?;
            if addr >= insns {
                return Err(DexError::HandlerAddrOutOfRange {
                    offset: at,
                    addr,
                    insns,
                });
            }
            Some(addr)
        } else {
            None
        };
        Ok(CatchHandler { catches, catch_all })
    }

    fn debug_lines(&self, start: usize) -> Result<Vec<LineEntry>, DexError> {
        let mut pos = start;
        let mut line = i64::from(self.raw.uleb(&mut pos)?);
        let params = self.raw.uleb(&mut pos)?;
        for _ in 0..params {
            self.raw.uleb(&mut pos)?;
        }
        let mut addr = 0u32;
        let mut out = Vec::new();
        let bad = |at: usize, what: &'static str| DexError::BadDebugInfo { offset: at, what };
        loop {
            let at = pos;
            let op = self.raw.u8(pos).map_err(|_| bad(at, "unterminated"))?;
            pos += 1;
            match op {
                0 => return Ok(out),
                1 => {
                    addr = addr
                        .checked_add(self.raw.uleb(&mut pos)?)
                        .ok_or_else(|| bad(at, "address overflow"))?;
                }
                2 => line += i64::from(self.raw.sleb(&mut pos)?),
                3 => {
                    self.raw.uleb(&mut pos)?;
                    self.raw.uleb(&mut pos)?;
                    self.raw.uleb(&mut pos)?;
                }
                4 => {
                    for _ in 0..4 {
                        self.raw.uleb(&mut pos)?;
                    }
                }
                5 | 6 | 9 => {
                    self.raw.uleb(&mut pos)?;
                }
                7 | 8 => {}
                _ => {
                    let adj = u32::from(op) - 10;
                    line += i64::from(adj % 15) - 4;
                    addr = addr
                        .checked_add(adj / 15)
                        .ok_or_else(|| bad(at, "address overflow"))?;
                    let l = u32::try_from(line).map_err(|_| bad(at, "negative line"))?;
                    out.push(LineEntry { addr, line: l });
                }
            }
        }
    }

    fn encoded_value(&self, pos: &mut usize, depth: u32) -> Result<CallSiteArg, DexError> {
        let at = *pos;
        let head = self.raw.u8(*pos)?;
        *pos += 1;
        let kind = head & 0x1f;
        let arg = usize::from(head >> 5);
        let unsupported = |what| DexError::Unsupported { offset: at, what };
        if kind == 0x1e {
            return Ok(CallSiteArg::Null);
        }
        if kind == 0x1f {
            return Ok(CallSiteArg::Bool(arg != 0));
        }
        if kind == 0x1c {
            if depth > 8 {
                return Err(unsupported("deeply nested array"));
            }
            let n = self.raw.uleb(pos)? as usize;
            self.raw.slice(*pos, n)?;
            let mut v = Vec::with_capacity(n);
            for _ in 0..n {
                v.push(self.encoded_value(pos, depth + 1)?);
            }
            return Ok(CallSiteArg::Array(v));
        }
        if kind == 0x1d {
            return Err(unsupported("annotation value"));
        }
        let len = arg + 1;
        let bytes = self.raw.slice(*pos, len)?;
        *pos += len;
        let mut unsigned = 0u64;
        for (i, b) in bytes.iter().enumerate() {
            unsigned |= u64::from(*b) << (8 * i);
        }
        let signed = || {
            let shift = 64 - 8 * len as u32;
            ((unsigned << shift) as i64) >> shift
        };
        let idx = unsigned as u32;
        Ok(match kind {
            0x00 | 0x02 | 0x04 | 0x06 => CallSiteArg::Int(signed()),
            0x03 => CallSiteArg::Int(unsigned as i64),
            0x10 => CallSiteArg::Float((unsigned << (8 * (4 - len.min(4)) as u32)) as u32),
            0x11 => CallSiteArg::Double(unsigned << (8 * (8 - len) as u32)),
            0x15 => CallSiteArg::MethodType(idx),
            0x16 => CallSiteArg::MethodHandle(idx),
            0x17 => CallSiteArg::String(self.string(at, "call site string", idx)?),
            0x18 => CallSiteArg::Type(idx),
            0x19 => CallSiteArg::Field(idx),
            0x1a => CallSiteArg::Method(idx),
            0x1b => CallSiteArg::Enum(idx),
            _ => return Err(unsupported("encoded value type")),
        })
    }

    fn class_members(&self, data_off: u32) -> Result<ClassMembers, DexError> {
        let mut pos = data_off as usize;
        let sf = self.raw.uleb(&mut pos)? as usize;
        let inf = self.raw.uleb(&mut pos)? as usize;
        let dm = self.raw.uleb(&mut pos)? as usize;
        let vm = self.raw.uleb(&mut pos)? as usize;
        let fields = |n: usize, pos: &mut usize| -> Result<Vec<Field>, DexError> {
            self.raw.slice(*pos, n.saturating_mul(2))?;
            let mut v = Vec::with_capacity(n);
            let mut idx = 0u32;
            for i in 0..n {
                let at = *pos;
                let diff = self.raw.uleb(pos)?;
                let flags = self.raw.uleb(pos)?;
                idx = if i == 0 {
                    diff
                } else {
                    idx.checked_add(diff)
                        .ok_or(DexError::BadLeb128 { offset: at })?
                };
                check_index(at, "field_id", idx, self.t.field_ids.1)?;
                v.push(self.field(idx, flags)?);
            }
            Ok(v)
        };
        let static_fields = fields(sf, &mut pos)?;
        let instance_fields = fields(inf, &mut pos)?;
        let methods = |n: usize, pos: &mut usize| -> Result<Vec<Method>, DexError> {
            self.raw.slice(*pos, n.saturating_mul(3))?;
            let mut v = Vec::with_capacity(n);
            let mut idx = 0u32;
            for i in 0..n {
                let at = *pos;
                let diff = self.raw.uleb(pos)?;
                let flags = self.raw.uleb(pos)?;
                let code_off = self.raw.uleb(pos)?;
                idx = if i == 0 {
                    diff
                } else {
                    idx.checked_add(diff)
                        .ok_or(DexError::BadLeb128 { offset: at })?
                };
                check_index(at, "method_id", idx, self.t.method_ids.1)?;
                if code_off != 0 {
                    self.check_file_offset(at, "code_item", code_off)?;
                }
                v.push(self.method(idx, flags, code_off)?);
            }
            Ok(v)
        };
        let direct = methods(dm, &mut pos)?;
        let virt = methods(vm, &mut pos)?;
        Ok((static_fields, instance_fields, direct, virt))
    }

    fn class(&self, i: u32) -> Result<Class, DexError> {
        let e = self.t.class_defs.0 + i as usize * 32;
        let class_idx = self.raw.u32(e)?;
        let access_flags = self.raw.u32(e + 4)?;
        let super_idx = self.raw.u32(e + 8)?;
        let interfaces_off = self.raw.u32(e + 12)?;
        let source_idx = self.raw.u32(e + 16)?;
        let class_data_off = self.raw.u32(e + 24)?;
        let static_values_off = self.raw.u32(e + 28)?;
        let descriptor = self.type_desc(e, "class_idx", class_idx)?;
        let superclass = if super_idx == NO_INDEX {
            None
        } else {
            Some(self.type_desc(e + 8, "superclass_idx", super_idx)?)
        };
        let interfaces = self.type_list(e + 12, interfaces_off)?;
        let source_file = if source_idx == NO_INDEX {
            None
        } else {
            Some(self.string(e + 16, "source_file_idx", source_idx)?)
        };
        let (static_fields, instance_fields, direct_methods, virtual_methods) =
            if class_data_off == 0 {
                (Vec::new(), Vec::new(), Vec::new(), Vec::new())
            } else {
                self.check_file_offset(e + 24, "class_data", class_data_off)?;
                self.class_members(class_data_off)?
            };
        let static_values = if static_values_off == 0 {
            Vec::new()
        } else {
            self.check_file_offset(e + 28, "static_values", static_values_off)?;
            let mut pos = static_values_off as usize;
            let n = self.raw.uleb(&mut pos)? as usize;
            self.raw.slice(pos, n)?;
            let mut v = Vec::with_capacity(n);
            for _ in 0..n {
                v.push(self.encoded_value(&mut pos, 0)?);
            }
            v
        };
        Ok(Class {
            descriptor,
            access_flags,
            superclass,
            interfaces,
            source_file,
            static_fields,
            instance_fields,
            direct_methods,
            virtual_methods,
            static_values,
        })
    }

    fn field_ref(&self, idx: u32) -> Result<FieldRef, DexError> {
        let e = self.t.field_ids.0 + idx as usize * 8;
        Ok(FieldRef {
            class: self.type_desc(e, "field class", u32::from(self.raw.u16(e)?))?,
            type_descriptor: self.type_desc(
                e + 2,
                "field type",
                u32::from(self.raw.u16(e + 2)?),
            )?,
            name: self.string(e + 4, "field name", self.raw.u32(e + 4)?)?,
        })
    }

    fn method_ref(&self, idx: u32) -> Result<MethodRef, DexError> {
        let e = self.t.method_ids.0 + idx as usize * 8;
        Ok(MethodRef {
            class: self.type_desc(e, "method class", u32::from(self.raw.u16(e)?))?,
            proto: self.proto(e + 2, u32::from(self.raw.u16(e + 2)?))?,
            name: self.string(e + 4, "method name", self.raw.u32(e + 4)?)?,
        })
    }
}

fn section(
    raw: &Raw<'_>,
    name_at: usize,
    item: usize,
    what: &'static str,
) -> Result<(usize, u32), DexError> {
    let size = raw.u32(name_at)?;
    let off = raw.u32(name_at + 4)? as usize;
    if size == 0 {
        return Ok((off, 0));
    }
    let len = (size as usize)
        .checked_mul(item)
        .ok_or(DexError::BadHeader {
            offset: name_at,
            what,
        })?;
    raw.slice(off, len).map_err(|_| DexError::BadHeader {
        offset: name_at,
        what,
    })?;
    if off < HEADER_SIZE {
        return Err(DexError::BadHeader {
            offset: name_at,
            what,
        });
    }
    Ok((off, size))
}

impl DexFile {
    /// Parses and checks one DEX file.
    ///
    /// coverage: android/dex 0x0000 0x0001 0x0002 0x0003 0x0004 0x0005 0x0006 0x0007 0x0008 0x1000 0x1001 0x2000 0x2001 0x2002 0x2003 0x2005
    pub fn parse(bytes: &[u8]) -> Result<DexFile, DexError> {
        let raw = Raw(bytes);
        let magic = raw.slice(0, 8)?;
        if &magic[0..4] != b"dex\n" || magic[7] != 0 || !magic[4..7].iter().all(u8::is_ascii_digit)
        {
            return Err(DexError::BadMagic);
        }
        let version = u32::from(magic[4] - b'0') * 100
            + u32::from(magic[5] - b'0') * 10
            + u32::from(magic[6] - b'0');
        if !(35..=41).contains(&version) {
            return Err(DexError::UnsupportedVersion(version));
        }
        raw.slice(0, HEADER_SIZE)?;
        let checksum = raw.u32(8)?;
        let actual = adler2::adler32_slice(&bytes[12..]);
        if actual != checksum {
            return Err(DexError::BadChecksum {
                expected: checksum,
                actual,
            });
        }
        let file_size = raw.u32(32)?;
        if file_size as usize != bytes.len() {
            return Err(DexError::BadHeader {
                offset: 32,
                what: "file_size differs from the file length",
            });
        }
        let header_size = raw.u32(36)?;
        if header_size as usize != HEADER_SIZE && !(version == 41 && header_size == 0x78) {
            return Err(DexError::BadHeader {
                offset: 36,
                what: "header_size",
            });
        }
        let endian = raw.u32(40)?;
        if endian != ENDIAN_TAG {
            return Err(DexError::UnsupportedEndian(endian));
        }
        let t = Tables {
            string_ids: section(&raw, 56, 4, "string_ids")?,
            type_ids: section(&raw, 64, 4, "type_ids")?,
            proto_ids: section(&raw, 72, 12, "proto_ids")?,
            field_ids: section(&raw, 80, 8, "field_ids")?,
            method_ids: section(&raw, 88, 8, "method_ids")?,
            class_defs: section(&raw, 96, 32, "class_defs")?,
        };
        if t.type_ids.1 > 0xffff || t.proto_ids.1 > 0xffff {
            return Err(DexError::BadHeader {
                offset: 64,
                what: "type_ids or proto_ids larger than 65535",
            });
        }
        let map_off = raw.u32(52)? as usize;
        let map_n = raw.u32(map_off)? as usize;
        raw.slice(map_off + 4, map_n.saturating_mul(12))?;
        let header = Header {
            version,
            checksum,
            file_size,
            string_ids: t.string_ids.1,
            type_ids: t.type_ids.1,
            proto_ids: t.proto_ids.1,
            field_ids: t.field_ids.1,
            method_ids: t.method_ids.1,
            class_defs: t.class_defs.1,
        };
        let r = Reader { raw, t };

        let strings = (0..r.t.string_ids.1)
            .map(|i| r.string(r.t.string_ids.0 + i as usize * 4, "string", i))
            .collect::<Result<Vec<_>, _>>()?;
        let types = (0..r.t.type_ids.1)
            .map(|i| r.type_desc(r.t.type_ids.0, "type", i))
            .collect::<Result<Vec<_>, _>>()?;
        let field_refs = (0..r.t.field_ids.1)
            .map(|i| r.field_ref(i))
            .collect::<Result<Vec<_>, _>>()?;
        let method_refs = (0..r.t.method_ids.1)
            .map(|i| r.method_ref(i))
            .collect::<Result<Vec<_>, _>>()?;

        let mut seen: HashMap<String, usize> = HashMap::new();
        let mut classes = Vec::with_capacity(r.t.class_defs.1 as usize);
        for i in 0..r.t.class_defs.1 {
            let c = r.class(i)?;
            if let Some(first) = seen.insert(c.descriptor.clone(), i as usize) {
                return Err(DexError::DuplicateClass {
                    descriptor: c.descriptor,
                    first,
                    second: i as usize,
                });
            }
            classes.push(c);
        }

        let mut method_handles = Vec::new();
        let mut call_sites = Vec::new();
        let map_off = r.raw.u32(52)? as usize;
        let map_n = r.raw.u32(map_off)? as usize;
        for i in 0..map_n {
            let e = map_off + 4 + i * 12;
            let kind = r.raw.u16(e)?;
            let n = r.raw.u32(e + 4)? as usize;
            let off = r.raw.u32(e + 8)? as usize;
            if version >= 38 && kind == 0x0008 {
                r.raw.slice(off, n.saturating_mul(8))?;
                for h in 0..n {
                    let at = off + h * 8;
                    let hk = r.raw.u16(at)?;
                    let id = u32::from(r.raw.u16(at + 4)?);
                    let target = match hk {
                        0..=3 => {
                            check_index(at, "method handle field", id, r.t.field_ids.1)?;
                            HandleTarget::Field(id)
                        }
                        4..=8 => {
                            check_index(at, "method handle method", id, r.t.method_ids.1)?;
                            HandleTarget::Method(id)
                        }
                        _ => {
                            return Err(DexError::BadHeader {
                                offset: at,
                                what: "method handle kind",
                            });
                        }
                    };
                    method_handles.push(MethodHandle { kind: hk, target });
                }
            }
            if version >= 38 && kind == 0x0007 {
                r.raw.slice(off, n.saturating_mul(4))?;
                for c in 0..n {
                    let at = off + c * 4;
                    let data = r.raw.u32(at)?;
                    r.check_file_offset(at, "call_site_item", data)?;
                    let mut pos = data as usize;
                    let count = r.raw.uleb(&mut pos)? as usize;
                    r.raw.slice(pos, count)?;
                    let mut args = Vec::with_capacity(count);
                    for _ in 0..count {
                        args.push(r.encoded_value(&mut pos, 0)?);
                    }
                    call_sites.push(CallSite { offset: data, args });
                }
            }
        }

        Ok(DexFile {
            header,
            strings,
            types,
            field_refs,
            method_refs,
            classes,
            method_handles,
            call_sites,
        })
    }

    /// Looks a class up by descriptor.
    pub fn class(&self, descriptor: &str) -> Option<&Class> {
        self.classes.iter().find(|c| c.descriptor == descriptor)
    }
}

/// The classes of all `classes.dex`, `classes2.dex`, ... of an APK.
#[derive(Debug, Clone, PartialEq)]
pub struct MultiDex {
    files: Vec<DexFile>,
    index: HashMap<String, (usize, usize)>,
}

fn dex_position(name: &str) -> Option<u32> {
    if name == "classes.dex" {
        return Some(1);
    }
    let n = name.strip_prefix("classes")?.strip_suffix(".dex")?;
    if n.is_empty() || n.starts_with('0') || !n.bytes().all(|b| b.is_ascii_digit()) {
        return None;
    }
    n.parse().ok().filter(|v| *v >= 2)
}

impl MultiDex {
    /// Parses members given as `(name, bytes)` in any order, ordered by
    /// `classes.dex`, `classes2.dex`, ... and rejects duplicate classes.
    pub fn parse(members: &[(&str, &[u8])]) -> Result<MultiDex, DexError> {
        let mut ordered = Vec::new();
        for (name, bytes) in members {
            let pos = dex_position(name).ok_or_else(|| DexError::BadDexName((*name).to_owned()))?;
            ordered.push((pos, *name, *bytes));
        }
        ordered.sort_by_key(|m| m.0);
        for w in ordered.windows(2) {
            if w[0].0 == w[1].0 {
                return Err(DexError::DuplicateDexName(w[0].1.to_owned()));
            }
        }
        let mut files = Vec::new();
        let mut index: HashMap<String, (usize, usize)> = HashMap::new();
        for (fi, (_, _, bytes)) in ordered.iter().enumerate() {
            let f = DexFile::parse(bytes)?;
            for (ci, c) in f.classes.iter().enumerate() {
                if let Some((first, _)) = index.insert(c.descriptor.clone(), (fi, ci)) {
                    return Err(DexError::DuplicateClass {
                        descriptor: c.descriptor.clone(),
                        first,
                        second: fi,
                    });
                }
            }
            files.push(f);
        }
        Ok(MultiDex { files, index })
    }

    /// The files in load order.
    pub fn files(&self) -> &[DexFile] {
        &self.files
    }

    /// The class with `descriptor` and the index of its file.
    pub fn class(&self, descriptor: &str) -> Option<(usize, &Class)> {
        let (f, c) = *self.index.get(descriptor)?;
        Some((f, &self.files[f].classes[c]))
    }

    /// Every class in load order with its file index.
    pub fn classes(&self) -> impl Iterator<Item = (usize, &Class)> {
        self.files
            .iter()
            .enumerate()
            .flat_map(|(i, f)| f.classes.iter().map(move |c| (i, c)))
    }
}
