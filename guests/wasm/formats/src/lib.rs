//! The WebAssembly module format: [`parse`] decodes and validates a binary
//! module and gives the [`Module`] relift lifts.
//!
//! Validation is wasmparser's, with the Wasm 2.0 feature set ([`FEATURES`]):
//! the MVP plus mutable globals, bulk memory, reference types, sign
//! extension, non-trapping float-to-int conversions, multi-value and SIMD,
//! plus threads. Later proposals (tail calls, GC, exceptions, memory64,
//! multiple memories) are refused here, so the lifter sees only modules of
//! that set.

use std::ops::Range;

use wasmparser::{
    CompositeInnerType, DataKind, ElementItems, ElementKind, ExternalKind, Operator, Parser,
    Payload, TypeRef, Validator, WasmFeatures,
};

/// The proposals a module may use: Wasm 2.0 and threads (shared memory,
/// atomics, wait and notify).
pub const FEATURES: WasmFeatures = WasmFeatures::WASM2.union(WasmFeatures::THREADS);

/// Why a module was refused.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Error {
    /// The byte offset in the module.
    pub offset: usize,
    /// What is wrong.
    pub message: String,
}

impl From<wasmparser::BinaryReaderError> for Error {
    fn from(e: wasmparser::BinaryReaderError) -> Error {
        Error {
            offset: e.offset() as usize,
            message: e.message().to_string(),
        }
    }
}

/// A value type.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum ValType {
    /// 32-bit integer.
    I32,
    /// 64-bit integer.
    I64,
    /// IEEE 754 binary32.
    F32,
    /// IEEE 754 binary64.
    F64,
    /// 128-bit vector.
    V128,
    /// A function reference.
    FuncRef,
    /// A host reference.
    ExternRef,
}

impl ValType {
    fn of(t: wasmparser::ValType) -> ValType {
        match t {
            wasmparser::ValType::I32 => ValType::I32,
            wasmparser::ValType::I64 => ValType::I64,
            wasmparser::ValType::F32 => ValType::F32,
            wasmparser::ValType::F64 => ValType::F64,
            wasmparser::ValType::V128 => ValType::V128,
            wasmparser::ValType::Ref(r) => ValType::of_ref(r),
        }
    }

    fn of_ref(r: wasmparser::RefType) -> ValType {
        if r.is_func_ref() {
            ValType::FuncRef
        } else {
            ValType::ExternRef
        }
    }
}

/// A function type.
#[derive(Clone, Debug, Default, PartialEq, Eq, Hash)]
pub struct FuncType {
    /// The parameter types.
    pub params: Vec<ValType>,
    /// The result types.
    pub results: Vec<ValType>,
}

/// A table type.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct TableType {
    /// The element type.
    pub elem: ValType,
    /// The initial size in elements.
    pub min: u64,
    /// The largest size, if any.
    pub max: Option<u64>,
}

/// A memory type, in 64 KiB pages.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct MemType {
    /// The initial size.
    pub min: u64,
    /// The largest size, if any.
    pub max: Option<u64>,
    /// Whether threads share it.
    pub shared: bool,
}

/// A global's type.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct GlobalType {
    /// The value type.
    pub ty: ValType,
    /// Whether it may be written.
    pub mutable: bool,
}

/// What an import brings in.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ImportKind {
    /// A function of this type index.
    Func(u32),
    /// A table.
    Table(TableType),
    /// A memory.
    Memory(MemType),
    /// A global.
    Global(GlobalType),
}

/// One import.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Import {
    /// The module name.
    pub module: String,
    /// The item name.
    pub name: String,
    /// What it is.
    pub kind: ImportKind,
}

/// A constant expression of Wasm 2.0: one instruction.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ConstExpr {
    /// `i32.const`.
    I32(i32),
    /// `i64.const`.
    I64(i64),
    /// `f32.const`, as its bits.
    F32(u32),
    /// `f64.const`, as its bits.
    F64(u64),
    /// `v128.const`.
    V128(u128),
    /// `ref.null`.
    RefNull,
    /// `ref.func` of this function index.
    RefFunc(u32),
    /// `global.get` of this (imported) global.
    Global(u32),
}

impl ConstExpr {
    fn of(e: &wasmparser::ConstExpr<'_>) -> Result<ConstExpr, Error> {
        let mut ops = e.get_operators_reader();
        let at = ops.original_position();
        let k = match ops.read()? {
            Operator::I32Const { value } => ConstExpr::I32(value),
            Operator::I64Const { value } => ConstExpr::I64(value),
            Operator::F32Const { value } => ConstExpr::F32(value.bits()),
            Operator::F64Const { value } => ConstExpr::F64(value.bits()),
            Operator::V128Const { value } => ConstExpr::V128(u128::from_le_bytes(*value.bytes())),
            Operator::RefNull { .. } => ConstExpr::RefNull,
            Operator::RefFunc { function_index } => ConstExpr::RefFunc(function_index),
            Operator::GlobalGet { global_index } => ConstExpr::Global(global_index),
            op => {
                return Err(Error {
                    offset: at as usize,
                    message: format!("constant expression {op:?} is not Wasm 2.0"),
                });
            }
        };
        Ok(k)
    }
}

/// A defined function's body.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Body {
    /// The module offset of the body (its local declarations).
    pub start: usize,
    /// The module offsets of its instructions, up to and including the
    /// final `end`.
    pub ops: Range<usize>,
    /// The declared locals after the parameters, one entry each.
    pub locals: Vec<ValType>,
}

/// A defined function.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Func {
    /// Its type index.
    pub ty: u32,
    /// Its body.
    pub body: Body,
}

/// A defined global.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Global {
    /// The value type.
    pub ty: ValType,
    /// Whether it may be written.
    pub mutable: bool,
    /// Its initial value.
    pub init: ConstExpr,
}

/// What an export names.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ExportKind {
    /// A function.
    Func,
    /// A table.
    Table,
    /// A memory.
    Memory,
    /// A global.
    Global,
}

/// One export.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Export {
    /// Its name.
    pub name: String,
    /// What it names.
    pub kind: ExportKind,
    /// The index in that space.
    pub index: u32,
}

/// When an element segment initializes a table.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ElemMode {
    /// At instantiation, into this table at this offset.
    Active {
        /// The table index.
        table: u32,
        /// The offset.
        offset: ConstExpr,
    },
    /// Only through `table.init`.
    Passive,
    /// Never: it declares functions for `ref.func`.
    Declared,
}

/// An element segment.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Elem {
    /// When it applies.
    pub mode: ElemMode,
    /// The element type.
    pub ty: ValType,
    /// The items, each `RefFunc`, `RefNull` or `Global`.
    pub items: Vec<ConstExpr>,
}

/// When a data segment initializes memory.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum DataMode {
    /// At instantiation, into this memory at this offset.
    Active {
        /// The memory index.
        memory: u32,
        /// The offset.
        offset: ConstExpr,
    },
    /// Only through `memory.init`.
    Passive,
}

/// A data segment.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Data {
    /// When it applies.
    pub mode: DataMode,
    /// The bytes.
    pub bytes: Vec<u8>,
}

/// A decoded, validated module. Every index space lists imports first.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct Module {
    /// The function types.
    pub types: Vec<FuncType>,
    /// The imports, in order.
    pub imports: Vec<Import>,
    /// The defined functions.
    pub funcs: Vec<Func>,
    /// The defined tables.
    pub tables: Vec<TableType>,
    /// The defined memories.
    pub memories: Vec<MemType>,
    /// The defined globals.
    pub globals: Vec<Global>,
    /// The exports.
    pub exports: Vec<Export>,
    /// The start function.
    pub start: Option<u32>,
    /// The element segments.
    pub elems: Vec<Elem>,
    /// The data segments.
    pub data: Vec<Data>,
}

impl Module {
    /// How many functions are imported.
    pub fn imported_funcs(&self) -> u32 {
        self.imports
            .iter()
            .filter(|i| matches!(i.kind, ImportKind::Func(_)))
            .count() as u32
    }

    /// The type of function `index`.
    ///
    /// # Panics
    ///
    /// `index` is past the function index space.
    pub fn func_type(&self, index: u32) -> &FuncType {
        &self.types[self.func_type_index(index) as usize]
    }

    /// The type index of function `index`.
    ///
    /// # Panics
    ///
    /// `index` is past the function index space.
    pub fn func_type_index(&self, index: u32) -> u32 {
        let mut n = index;
        for i in &self.imports {
            if let ImportKind::Func(t) = i.kind {
                if n == 0 {
                    return t;
                }
                n -= 1;
            }
        }
        self.funcs[n as usize].ty
    }

    /// The global index space: imported globals' types first.
    pub fn global_types(&self) -> Vec<GlobalType> {
        let mut out: Vec<GlobalType> = self
            .imports
            .iter()
            .filter_map(|i| match i.kind {
                ImportKind::Global(g) => Some(g),
                _ => None,
            })
            .collect();
        out.extend(self.globals.iter().map(|g| GlobalType {
            ty: g.ty,
            mutable: g.mutable,
        }));
        out
    }

    /// The table index space: imported tables first.
    pub fn table_types(&self) -> Vec<TableType> {
        let mut out: Vec<TableType> = self
            .imports
            .iter()
            .filter_map(|i| match i.kind {
                ImportKind::Table(t) => Some(t),
                _ => None,
            })
            .collect();
        out.extend(self.tables.iter().copied());
        out
    }

    /// The memory index space: an imported memory first.
    pub fn memory_types(&self) -> Vec<MemType> {
        let mut out: Vec<MemType> = self
            .imports
            .iter()
            .filter_map(|i| match i.kind {
                ImportKind::Memory(m) => Some(m),
                _ => None,
            })
            .collect();
        out.extend(self.memories.iter().copied());
        out
    }
}

fn table_type(t: wasmparser::TableType) -> TableType {
    TableType {
        elem: ValType::of_ref(t.element_type),
        min: t.initial,
        max: t.maximum,
    }
}

fn mem_type(m: wasmparser::MemoryType) -> MemType {
    MemType {
        min: m.initial,
        max: m.maximum,
        shared: m.shared,
    }
}

fn global_type(g: wasmparser::GlobalType) -> GlobalType {
    GlobalType {
        ty: ValType::of(g.content_type),
        mutable: g.mutable,
    }
}

/// An unsigned LEB128 of at most 32 bits at `bytes[*at..]`, which moves `at`
/// past it: at most five bytes, and no bits set past bit 31.
fn u32_leb(bytes: &[u8], at: &mut usize) -> Result<u32, Error> {
    let bad = |at: usize, message: &str| Error {
        offset: at,
        message: message.into(),
    };
    let mut v = 0u32;
    for i in 0..5 {
        let b = *bytes.get(*at).ok_or_else(|| bad(*at, "unexpected end"))?;
        *at += 1;
        if i == 4 && b & 0xf0 != 0 {
            return Err(bad(*at - 1, "integer representation too long"));
        }
        v |= u32::from(b & 0x7f) << (7 * i);
        if b & 0x80 == 0 {
            return Ok(v);
        }
    }
    Err(bad(*at, "integer representation too long"))
}

/// The memory section's limits as Wasm 2.0 reads them: unsigned 32-bit
/// LEB128s, which wasmparser reads as 64-bit ones for memory64.
fn u32_limits(bytes: &[u8], range: Range<usize>) -> Result<(), Error> {
    let mut at = range.start;
    let n = u32_leb(bytes, &mut at)?;
    for _ in 0..n {
        let flags = *bytes.get(at).ok_or_else(|| Error {
            offset: at,
            message: "unexpected end".into(),
        })?;
        at += 1;
        u32_leb(bytes, &mut at)?;
        if flags & 1 != 0 {
            u32_leb(bytes, &mut at)?;
        }
    }
    Ok(())
}

/// Decodes and validates the binary module `bytes`.
///
/// # Errors
///
/// The bytes are malformed or the module is invalid.
pub fn parse(bytes: &[u8]) -> Result<Module, Error> {
    let mut v = Validator::new_with_features(FEATURES);
    let mut m = Module::default();
    let mut func_types: Vec<u32> = Vec::new();
    for payload in Parser::new(0).parse_all(bytes) {
        let payload = payload?;
        // The validator handles custom sections and checks the data count.
        // coverage: wasm/sections 0 12
        match v.payload(&payload)? {
            wasmparser::ValidPayload::Func(f, body) => {
                let mut fv = f.into_validator(Default::default());
                fv.validate(&body)?;
            }
            wasmparser::ValidPayload::End(_) => break,
            _ => {}
        }
        match payload {
            // coverage: wasm/sections 1
            Payload::TypeSection(r) => {
                for group in r {
                    for t in group?.into_types() {
                        let CompositeInnerType::Func(f) = &t.composite_type.inner else {
                            return Err(Error {
                                offset: 0,
                                message: "a type that is not a function type".into(),
                            });
                        };
                        m.types.push(FuncType {
                            params: f.params().iter().map(|&p| ValType::of(p)).collect(),
                            results: f.results().iter().map(|&p| ValType::of(p)).collect(),
                        });
                    }
                }
            }
            // coverage: wasm/sections 2
            Payload::ImportSection(r) => {
                for i in r.into_imports() {
                    let i = i?;
                    let kind = match i.ty {
                        TypeRef::Func(t) | TypeRef::FuncExact(t) => ImportKind::Func(t),
                        TypeRef::Table(t) => ImportKind::Table(table_type(t)),
                        TypeRef::Memory(t) => ImportKind::Memory(mem_type(t)),
                        TypeRef::Global(t) => ImportKind::Global(global_type(t)),
                        TypeRef::Tag(_) => {
                            return Err(Error {
                                offset: 0,
                                message: "a tag import".into(),
                            });
                        }
                    };
                    m.imports.push(Import {
                        module: i.module.to_string(),
                        name: i.name.to_string(),
                        kind,
                    });
                }
            }
            // coverage: wasm/sections 3
            Payload::FunctionSection(r) => {
                for t in r {
                    func_types.push(t?);
                }
            }
            // coverage: wasm/sections 4
            Payload::TableSection(r) => {
                for t in r {
                    m.tables.push(table_type(t?.ty));
                }
            }
            // coverage: wasm/sections 5
            Payload::MemorySection(r) => {
                let s = r.range();
                u32_limits(bytes, s.start as usize..s.end as usize)?;
                for t in r {
                    m.memories.push(mem_type(t?));
                }
            }
            // coverage: wasm/sections 6
            Payload::GlobalSection(r) => {
                for g in r {
                    let g = g?;
                    let t = global_type(g.ty);
                    m.globals.push(Global {
                        ty: t.ty,
                        mutable: t.mutable,
                        init: ConstExpr::of(&g.init_expr)?,
                    });
                }
            }
            // coverage: wasm/sections 7
            Payload::ExportSection(r) => {
                for e in r {
                    let e = e?;
                    let kind = match e.kind {
                        ExternalKind::Func | ExternalKind::FuncExact => ExportKind::Func,
                        ExternalKind::Table => ExportKind::Table,
                        ExternalKind::Memory => ExportKind::Memory,
                        ExternalKind::Global => ExportKind::Global,
                        ExternalKind::Tag => {
                            return Err(Error {
                                offset: 0,
                                message: "a tag export".into(),
                            });
                        }
                    };
                    m.exports.push(Export {
                        name: e.name.to_string(),
                        kind,
                        index: e.index,
                    });
                }
            }
            // coverage: wasm/sections 8
            Payload::StartSection { func, .. } => m.start = Some(func),
            // coverage: wasm/sections 9
            Payload::ElementSection(r) => {
                for e in r {
                    let e = e?;
                    let mode = match e.kind {
                        ElementKind::Passive => ElemMode::Passive,
                        ElementKind::Declared => ElemMode::Declared,
                        ElementKind::Active {
                            table_index,
                            offset_expr,
                        } => ElemMode::Active {
                            table: table_index.unwrap_or(0),
                            offset: ConstExpr::of(&offset_expr)?,
                        },
                    };
                    let (ty, items) = match e.items {
                        ElementItems::Functions(r) => (
                            ValType::FuncRef,
                            r.into_iter()
                                .map(|f| f.map(ConstExpr::RefFunc).map_err(Error::from))
                                .collect::<Result<Vec<_>, _>>()?,
                        ),
                        ElementItems::Expressions(t, r) => (
                            ValType::of_ref(t),
                            r.into_iter()
                                .map(|x| ConstExpr::of(&x?))
                                .collect::<Result<Vec<_>, _>>()?,
                        ),
                    };
                    m.elems.push(Elem { mode, ty, items });
                }
            }
            // coverage: wasm/sections 11
            Payload::DataSection(r) => {
                for d in r {
                    let d = d?;
                    let mode = match d.kind {
                        DataKind::Passive => DataMode::Passive,
                        DataKind::Active {
                            memory_index,
                            offset_expr,
                        } => DataMode::Active {
                            memory: memory_index,
                            offset: ConstExpr::of(&offset_expr)?,
                        },
                    };
                    m.data.push(Data {
                        mode,
                        bytes: d.data.to_vec(),
                    });
                }
            }
            // coverage: wasm/sections 10
            Payload::CodeSectionEntry(body) => {
                let ty = func_types[m.funcs.len()];
                let mut locals = Vec::new();
                let mut lr = body.get_locals_reader()?;
                for _ in 0..lr.get_count() {
                    let (n, t) = lr.read()?;
                    locals.extend(std::iter::repeat_n(ValType::of(t), n as usize));
                }
                let ops = body.get_operators_reader()?;
                m.funcs.push(Func {
                    ty,
                    body: Body {
                        start: body.range().start as usize,
                        ops: ops.original_position() as usize..body.range().end as usize,
                        locals,
                    },
                });
            }
            _ => {}
        }
    }
    Ok(m)
}

#[cfg(test)]
mod tests {
    use super::u32_leb;

    #[test]
    fn limits_accept_the_last_four_bits_but_not_a_fifth() {
        let mut at = 0;
        let mut bytes = [0xff, 0xff, 0xff, 0xff, 0x0f];
        assert_eq!(u32_leb(&bytes, &mut at), Ok(u32::MAX));
        assert_eq!(at, bytes.len());
        bytes[4] = 0x10;
        assert_eq!(u32_leb(&bytes, &mut 0).unwrap_err().offset, 4);
    }
}
