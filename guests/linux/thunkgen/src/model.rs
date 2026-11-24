//! The C interface of one library as one target's compiler sees it: types,
//! records, enums and functions, independent of where they came from
//! (headers through clang, or an API registry).

use std::collections::BTreeMap;

/// A C arithmetic or void type.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord, Hash)]
pub enum Prim {
    /// `void`.
    Void,
    /// `_Bool`.
    Bool,
    /// `char` (signed on x86).
    Char,
    /// `signed char`.
    SChar,
    /// `unsigned char`.
    UChar,
    /// `short`.
    Short,
    /// `unsigned short`.
    UShort,
    /// `int`.
    Int,
    /// `unsigned int`.
    UInt,
    /// `long`.
    Long,
    /// `unsigned long`.
    ULong,
    /// `long long`.
    LongLong,
    /// `unsigned long long`.
    ULongLong,
    /// `__int128`.
    Int128,
    /// `unsigned __int128`.
    UInt128,
    /// `float`.
    Float,
    /// `double`.
    Double,
    /// `long double`.
    LongDouble,
}

impl Prim {
    /// True for the floating types.
    pub fn is_float(self) -> bool {
        matches!(self, Prim::Float | Prim::Double | Prim::LongDouble)
    }

    /// True for the signed integer types.
    pub fn is_signed(self) -> bool {
        matches!(
            self,
            Prim::Char
                | Prim::SChar
                | Prim::Short
                | Prim::Int
                | Prim::Long
                | Prim::LongLong
                | Prim::Int128
        )
    }

    /// The C spelling.
    pub fn c_name(self) -> &'static str {
        match self {
            Prim::Void => "void",
            Prim::Bool => "_Bool",
            Prim::Char => "char",
            Prim::SChar => "signed char",
            Prim::UChar => "unsigned char",
            Prim::Short => "short",
            Prim::UShort => "unsigned short",
            Prim::Int => "int",
            Prim::UInt => "unsigned int",
            Prim::Long => "long",
            Prim::ULong => "unsigned long",
            Prim::LongLong => "long long",
            Prim::ULongLong => "unsigned long long",
            Prim::Int128 => "__int128",
            Prim::UInt128 => "unsigned __int128",
            Prim::Float => "float",
            Prim::Double => "double",
            Prim::LongDouble => "long double",
        }
    }
}

/// A C type.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Ty {
    /// An arithmetic type or void.
    Prim(Prim),
    /// A `const` qualified type.
    Const(Box<Ty>),
    /// A pointer.
    Ptr(Box<Ty>),
    /// An array; `None` for an incomplete one (`T[]`).
    Array(Box<Ty>, Option<u64>),
    /// A struct or union, by index into [`Api::records`].
    Record(usize),
    /// An enum, by index into [`Api::enums`].
    Enum(usize),
    /// A typedef name, by name in [`Api::typedefs`].
    Named(String),
    /// A function type.
    Func(Box<FnTy>),
    /// `__builtin_va_list`.
    VaList,
    /// A type the model does not represent, with its spelling; an error
    /// only where a thunk needs it.
    Other(String),
}

impl Ty {
    /// The type with `const` and typedef names removed at the top. The C
    /// library's `va_list` names stop at [`Ty::VaList`], whatever the
    /// target spells them as (a `char *` on i386).
    pub fn strip<'a>(&'a self, api: &'a Api) -> &'a Ty {
        static VA_LIST: Ty = Ty::VaList;
        let mut t = self;
        loop {
            t = match t {
                Ty::Const(i) => i,
                Ty::Named(n) if is_va_list(n) => return &VA_LIST,
                Ty::Named(n) => match api.typedefs.get(n) {
                    Some(i) => i,
                    None => return t,
                },
                _ => return t,
            };
        }
    }

    /// True when the type, typedefs followed, is `const` at the top.
    pub fn is_const(&self, api: &Api) -> bool {
        let mut t = self;
        loop {
            t = match t {
                Ty::Const(_) => return true,
                Ty::Named(n) => match api.typedefs.get(n) {
                    Some(i) => i,
                    None => return false,
                },
                _ => return false,
            };
        }
    }
}

/// True for the names of the C library's variable argument list type.
pub fn is_va_list(name: &str) -> bool {
    matches!(
        name,
        "va_list" | "__gnuc_va_list" | "__builtin_va_list" | "__va_list"
    )
}

/// A function type.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct FnTy {
    /// The result.
    pub ret: Ty,
    /// The parameters.
    pub params: Vec<Ty>,
    /// True for `...`.
    pub variadic: bool,
}

/// One member of a record.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Field {
    /// The name; empty for an anonymous member or an unnamed bitfield.
    pub name: String,
    /// The type.
    pub ty: Ty,
    /// The width of a bitfield.
    pub bits: Option<u32>,
    /// An `aligned` attribute in bytes.
    pub align: Option<u64>,
}

/// A struct or union.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Record {
    /// The tag (`z_stream_s`); empty when anonymous.
    pub tag: String,
    /// A typedef that names an anonymous record (`SDL_Rect`).
    pub typedef: String,
    /// True for a union.
    pub union: bool,
    /// False for a declared but never defined record.
    pub complete: bool,
    /// `packed` attribute.
    pub packed: bool,
    /// An `aligned` attribute in bytes.
    pub align: Option<u64>,
    /// The members.
    pub fields: Vec<Field>,
}

impl Record {
    /// The C spelling: `struct tag`, the typedef name, or a placeholder.
    pub fn spelling(&self) -> String {
        if !self.tag.is_empty() {
            format!(
                "{} {}",
                if self.union { "union" } else { "struct" },
                self.tag
            )
        } else if !self.typedef.is_empty() {
            self.typedef.clone()
        } else {
            String::new()
        }
    }
}

/// An enum.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Enum {
    /// The tag; empty when anonymous.
    pub tag: String,
    /// The integer type the enum has.
    pub repr: Prim,
    /// The constants.
    pub values: Vec<(String, i128)>,
}

/// A function declaration.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Func {
    /// The name.
    pub name: String,
    /// The parameter names (empty where the header gives none).
    pub params: Vec<String>,
    /// The type.
    pub ty: FnTy,
    /// The header that declares it.
    pub file: String,
}

/// One library interface for one target.
#[derive(Clone, Debug, Default)]
pub struct Api {
    /// Every struct and union.
    pub records: Vec<Record>,
    /// Every enum.
    pub enums: Vec<Enum>,
    /// Typedef name to type.
    pub typedefs: BTreeMap<String, Ty>,
    /// The functions declared in the library's own headers, in order.
    pub funcs: Vec<Func>,
    /// The variables the library's own headers declare `extern`, in order:
    /// name and type.
    pub vars: Vec<(String, Ty)>,
}

impl Api {
    /// The record whose tag or naming typedef is `name`.
    pub fn record(&self, name: &str) -> Option<usize> {
        self.records
            .iter()
            .position(|r| r.complete && (r.tag == name || r.typedef == name))
            .or_else(|| {
                self.records
                    .iter()
                    .position(|r| r.tag == name || r.typedef == name)
            })
    }

    /// The function called `name`.
    pub fn func(&self, name: &str) -> Option<&Func> {
        self.funcs.iter().find(|f| f.name == name)
    }
}
