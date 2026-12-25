//! What the lifter asks of the class a method belongs to: the [`Pool`]
//! (the slot sizes of field and method descriptors and the kinds of
//! constants, all the stack pass needs) and the [`Resolver`] (every
//! reference resolved at build time to an id, an offset, an address or a
//! call target). The guest implements both from its class files, so this
//! crate never reads one.

/// A value type of a descriptor.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Type {
    /// `Z`.
    Boolean,
    /// `B`.
    Byte,
    /// `C`.
    Char,
    /// `S`.
    Short,
    /// `I`.
    Int,
    /// `F`.
    Float,
    /// `J`.
    Long,
    /// `D`.
    Double,
    /// `L...;` or `[...`.
    Ref,
    /// `V`, a method result only.
    Void,
}

impl Type {
    /// The operand stack slots a value of the type takes.
    pub fn slots(self) -> u16 {
        match self {
            Type::Void => 0,
            Type::Long | Type::Double => 2,
            _ => 1,
        }
    }

    /// The type of the descriptor `d` (`I`, `Ljava/lang/String;`, `[J`).
    pub fn parse(d: &str) -> Option<Type> {
        Some(match d.as_bytes().first()? {
            b'Z' => Type::Boolean,
            b'B' => Type::Byte,
            b'C' => Type::Char,
            b'S' => Type::Short,
            b'I' => Type::Int,
            b'F' => Type::Float,
            b'J' => Type::Long,
            b'D' => Type::Double,
            b'L' | b'[' => Type::Ref,
            b'V' => Type::Void,
            _ => return None,
        })
    }

    /// The width in bits of a field of the type in memory.
    pub fn bits(self) -> u32 {
        match self {
            Type::Boolean | Type::Byte => 8,
            Type::Char | Type::Short => 16,
            Type::Long | Type::Double => 64,
            Type::Void => 0,
            _ => 32,
        }
    }
}

/// A method descriptor as the stack sees it.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Sig {
    /// The argument slots, without the receiver.
    pub args: u16,
    /// The result type.
    pub ret: Type,
}

impl Sig {
    /// The signature of the method descriptor `d` (`(IJLjava/lang/String;)V`).
    pub fn parse(d: &str) -> Option<Sig> {
        let b = d.as_bytes();
        if b.first() != Some(&b'(') {
            return None;
        }
        let mut i = 1;
        let mut args = 0u16;
        while *b.get(i)? != b')' {
            let start = i;
            while b.get(i) == Some(&b'[') {
                i += 1;
            }
            match b.get(i)? {
                b'L' => i += d[i..].find(';')? + 1,
                _ => i += 1,
            }
            let t = if b[start] == b'[' {
                Type::Ref
            } else {
                Type::parse(&d[start..i])?
            };
            if t == Type::Void {
                return None;
            }
            args += t.slots();
        }
        Some(Sig {
            args,
            ret: Type::parse(&d[i + 1..])?,
        })
    }
}

/// A loadable constant of the pool, for `ldc`, `ldc_w` and `ldc2_w`.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Const {
    /// `CONSTANT_Integer`.
    Int(i32),
    /// `CONSTANT_Float`, as bits.
    Float(u32),
    /// `CONSTANT_Long`.
    Long(i64),
    /// `CONSTANT_Double`, as bits.
    Double(u64),
    /// `CONSTANT_String`, resolved by [`Resolver::string`].
    String,
    /// `CONSTANT_Class` (class files 49 and later), resolved by
    /// [`Resolver::class`].
    Class,
}

/// The kind of an invoke.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Invoke {
    /// `invokevirtual`.
    Virtual,
    /// `invokespecial`.
    Special,
    /// `invokestatic`.
    Static,
    /// `invokeinterface`.
    Interface,
}

/// The element type of an array access.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Arr {
    /// `iaload`, `iastore`.
    Int,
    /// `laload`, `lastore`.
    Long,
    /// `faload`, `fastore`.
    Float,
    /// `daload`, `dastore`.
    Double,
    /// `aaload`, `aastore`.
    Ref,
    /// `baload`, `bastore` (byte and boolean arrays).
    Byte,
    /// `caload`, `castore`.
    Char,
    /// `saload`, `sastore`.
    Short,
}

/// The pool facts the stack pass and the lifter read.
pub trait Pool {
    /// The constant at `index`, for `ldc`.
    fn constant(&self, index: u16) -> Option<Const>;
    /// The type of the field the `Fieldref` at `index` names.
    fn field_type(&self, index: u16) -> Option<Type>;
    /// The signature of the method the `Methodref` or
    /// `InterfaceMethodref` at `index` names.
    fn method_sig(&self, index: u16) -> Option<Sig>;
}

/// Where a resolved invoke goes.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Target {
    /// A direct call of the method's code address: static, special,
    /// private or final methods.
    Direct(u64),
    /// A virtual call through the vtable slot.
    Virtual(u32),
    /// An interface call: the interface's class id and the slot.
    Interface {
        /// The interface's class id.
        iface: u32,
        /// The method's slot in the interface.
        slot: u32,
    },
}

/// A resolved static field.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct StaticField {
    /// The address of its slot.
    pub addr: u64,
    /// The class to initialize first, when initialization is not known to
    /// have happened.
    pub init: Option<u32>,
}

/// What a class must have done before an instruction runs: the class to
/// initialize first, when initialization is not known to have happened.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum InitAt {
    /// `new` of the class at the index.
    New,
    /// `invokestatic` of the method at the index.
    InvokeStatic,
}

/// A reference that does not resolve: the linkage-error kind (one of
/// [`crate::linkage`], `enum rl_j_linkage` of `jobj.h`) and the id of its
/// `"pkg/Cls.name:desc"` string in the program's name table. The
/// instruction lifts to `rl_j_throw_linkage(e, kind, name)`.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Link {
    /// The kind.
    pub kind: u32,
    /// The name id.
    pub name: u32,
}

/// Build-time resolution of every reference a method makes. An `Err` is a
/// reference that does not resolve.
pub trait Resolver: Pool {
    /// The class id of the `Class` at `index`.
    fn class(&self, index: u16) -> Result<u32, Link>;
    /// The class id of the array whose element is the class at `index`,
    /// for `anewarray`.
    fn array_class(&self, index: u16) -> Result<u32, Link>;
    /// The class id of the primitive array of `newarray`'s type code
    /// `atype` (4 boolean to 11 long).
    fn primitive_array(&self, atype: u8) -> Result<u32, Link>;
    /// The byte offset of the instance field the `Fieldref` at `index`
    /// names.
    fn instance_field(&self, index: u16) -> Result<u32, Link>;
    /// The static field the `Fieldref` at `index` names.
    fn static_field(&self, index: u16) -> Result<StaticField, Link>;
    /// The target of an invoke of `kind` of the method at `index`.
    fn method(&self, kind: Invoke, index: u16) -> Result<Target, Link>;
    /// The interned-string id of the `String` at `index`.
    fn string(&self, index: u16) -> Result<u32, Link>;
    /// The class to initialize before the instruction `at` of the entry
    /// at `index` runs, if any.
    fn init(&self, at: InitAt, index: u16) -> Option<u32>;
}
