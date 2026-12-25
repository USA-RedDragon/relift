//! Class files (The Java Virtual Machine Specification, chapter 4), read
//! from bytes with bounds checks: the constant pool, the class's own
//! fields, methods and attributes, and the attributes the lifter needs
//! decoded: `Code` with its exception table, the CLDC preverifier's
//! `StackMap`, `Exceptions`, `ConstantValue`, `InnerClasses`, `SourceFile`
//! and `LineNumberTable`. Every other attribute is kept as raw bytes by name.
//!
//! Versions 45.0 (JDK 1.0.2) to 49.0 (J2SE 5.0) are read: the range Java ME
//! toolchains wrote for CLDC.

use std::fmt;

/// The lowest major version read.
pub const MIN_MAJOR: u16 = 45;
/// The highest major version read.
pub const MAX_MAJOR: u16 = 49;

/// Why a class file was refused.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum ClassError {
    /// The data ends inside a structure.
    Truncated {
        /// Where the read started.
        offset: usize,
        /// What was being read.
        what: &'static str,
    },
    /// The first four bytes are not `0xCAFEBABE`.
    BadMagic,
    /// The version is outside [`MIN_MAJOR`]..=[`MAX_MAJOR`].
    Version {
        /// The major version.
        major: u16,
        /// The minor version.
        minor: u16,
    },
    /// A constant pool entry has an unknown tag.
    BadTag {
        /// The entry's index.
        index: u16,
        /// The tag.
        tag: u8,
    },
    /// A constant pool index is zero, out of range, the unusable slot after
    /// a long or double, or names an entry of the wrong kind.
    BadIndex {
        /// The index.
        index: u16,
        /// What the index should name.
        want: &'static str,
    },
    /// A modified UTF-8 string is malformed.
    BadUtf8 {
        /// The entry's index.
        index: u16,
    },
    /// An attribute's length does not match its contents.
    AttributeLength {
        /// The attribute's name.
        name: String,
    },
    /// A stack map frame or verification type has an unknown tag.
    BadFrame {
        /// The tag.
        tag: u8,
    },
    /// Bytes are left after the last attribute.
    TrailingBytes {
        /// How many.
        count: usize,
    },
}

impl fmt::Display for ClassError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Truncated { offset, what } => {
                write!(f, "data ends inside {what} at byte {offset}")
            }
            Self::BadMagic => write!(f, "not a class file (no 0xCAFEBABE magic)"),
            Self::Version { major, minor } => write!(
                f,
                "class file version {major}.{minor} is outside {MIN_MAJOR}.0 to {MAX_MAJOR}.x"
            ),
            Self::BadTag { index, tag } => {
                write!(f, "constant pool entry {index} has unknown tag {tag}")
            }
            Self::BadIndex { index, want } => {
                write!(f, "constant pool index {index} does not name a {want}")
            }
            Self::BadUtf8 { index } => {
                write!(f, "constant pool entry {index} is not modified UTF-8")
            }
            Self::AttributeLength { name } => {
                write!(f, "attribute {name} does not match its length")
            }
            Self::BadFrame { tag } => write!(f, "stack map has unknown tag {tag}"),
            Self::TrailingBytes { count } => {
                write!(f, "{count} bytes after the end of the class file")
            }
        }
    }
}

impl std::error::Error for ClassError {}

/// One constant pool entry.
#[derive(Clone, Debug, PartialEq)]
pub enum Constant {
    /// Index 0 and the slot after a long or double.
    Unusable,
    /// `CONSTANT_Utf8`, decoded from modified UTF-8.
    Utf8(String),
    /// `CONSTANT_Integer`.
    Integer(i32),
    /// `CONSTANT_Float`, as its bits.
    Float(u32),
    /// `CONSTANT_Long`.
    Long(i64),
    /// `CONSTANT_Double`, as its bits.
    Double(u64),
    /// `CONSTANT_Class`: the name's index.
    Class(u16),
    /// `CONSTANT_String`: the value's index.
    String(u16),
    /// `CONSTANT_Fieldref`: class and name-and-type indices.
    FieldRef(u16, u16),
    /// `CONSTANT_Methodref`.
    MethodRef(u16, u16),
    /// `CONSTANT_InterfaceMethodref`.
    InterfaceMethodRef(u16, u16),
    /// `CONSTANT_NameAndType`: name and descriptor indices.
    NameAndType(u16, u16),
}

/// A verification type of a stack map frame.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum VType {
    /// `Top`.
    Top,
    /// `Integer`.
    Integer,
    /// `Float`.
    Float,
    /// `Double` (one entry; the second slot is implied).
    Double,
    /// `Long` (one entry; the second slot is implied).
    Long,
    /// `Null`.
    Null,
    /// `UninitializedThis`.
    UninitializedThis,
    /// `Object`: the class's constant pool index.
    Object(u16),
    /// `Uninitialized`: the offset of the `new` that made it.
    Uninitialized(u16),
}

/// One frame of a method's stack map, with its offset made absolute.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Frame {
    /// The bytecode offset the frame describes.
    pub offset: u32,
    /// Every local slot's type.
    pub locals: Vec<VType>,
    /// The operand stack, bottom first.
    pub stack: Vec<VType>,
}

/// One row of a `Code` attribute's exception table.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Handler {
    /// First covered offset.
    pub start: u16,
    /// First offset after the covered range.
    pub end: u16,
    /// The handler's offset.
    pub handler: u16,
    /// The caught class's constant pool index, 0 for any.
    pub catch_type: u16,
}

/// A `Code` attribute.
#[derive(Clone, Debug, PartialEq)]
pub struct Code {
    /// The operand stack's largest depth, in slots.
    pub max_stack: u16,
    /// The number of local slots.
    pub max_locals: u16,
    /// The bytecode.
    pub code: Vec<u8>,
    /// The exception table.
    pub handlers: Vec<Handler>,
    /// The frames of the CLDC `StackMap`, if the method has one.
    pub frames: Option<Vec<Frame>>,
    /// The `(start offset, line)` pairs of `LineNumberTable`.
    pub lines: Vec<(u16, u16)>,
    /// The other attributes, by name.
    pub attributes: Vec<Attribute>,
}

/// An attribute relift keeps undecoded.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Attribute {
    /// The attribute's name.
    pub name: String,
    /// Its bytes.
    pub data: Vec<u8>,
}

/// A field or a method.
#[derive(Clone, Debug, PartialEq)]
pub struct Member {
    /// The access flags.
    pub access: u16,
    /// The name.
    pub name: String,
    /// The descriptor.
    pub descriptor: String,
    /// `Code`, for a method with a body.
    pub code: Option<Code>,
    /// `Exceptions`: the declared classes' constant pool indices.
    pub exceptions: Vec<u16>,
    /// `ConstantValue`: the constant pool index, for a field.
    pub constant_value: Option<u16>,
    /// The other attributes.
    pub attributes: Vec<Attribute>,
}

/// One `InnerClasses` row.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct InnerClass {
    /// The inner class's constant pool index.
    pub inner: u16,
    /// The outer class's index, 0 when none.
    pub outer: u16,
    /// The simple name's index, 0 when anonymous.
    pub name: u16,
    /// The access flags.
    pub access: u16,
}

/// A parsed class file.
#[derive(Clone, Debug, PartialEq)]
pub struct ClassFile {
    /// The minor version.
    pub minor: u16,
    /// The major version.
    pub major: u16,
    /// The constant pool, indexed from 1 (entry 0 is [`Constant::Unusable`]).
    pub pool: Vec<Constant>,
    /// The access flags.
    pub access: u16,
    /// The class's binary name (`a/b/C`).
    pub name: String,
    /// The superclass's binary name, `None` only for `java/lang/Object`.
    pub super_name: Option<String>,
    /// The interfaces' binary names.
    pub interfaces: Vec<String>,
    /// The fields.
    pub fields: Vec<Member>,
    /// The methods.
    pub methods: Vec<Member>,
    /// `SourceFile`, if present.
    pub source_file: Option<String>,
    /// `InnerClasses` rows.
    pub inner_classes: Vec<InnerClass>,
    /// The other attributes.
    pub attributes: Vec<Attribute>,
}

struct Reader<'a> {
    data: &'a [u8],
    pos: usize,
}

impl<'a> Reader<'a> {
    fn take(&mut self, n: usize, what: &'static str) -> Result<&'a [u8], ClassError> {
        let end = self.pos.checked_add(n).filter(|&e| e <= self.data.len());
        let Some(end) = end else {
            return Err(ClassError::Truncated {
                offset: self.pos,
                what,
            });
        };
        let out = &self.data[self.pos..end];
        self.pos = end;
        Ok(out)
    }

    fn u8(&mut self, what: &'static str) -> Result<u8, ClassError> {
        Ok(self.take(1, what)?[0])
    }

    fn u16(&mut self, what: &'static str) -> Result<u16, ClassError> {
        let b = self.take(2, what)?;
        Ok(u16::from_be_bytes([b[0], b[1]]))
    }

    fn u32(&mut self, what: &'static str) -> Result<u32, ClassError> {
        let b = self.take(4, what)?;
        Ok(u32::from_be_bytes([b[0], b[1], b[2], b[3]]))
    }

    fn rest(&self) -> usize {
        self.data.len() - self.pos
    }
}

/// Decodes modified UTF-8 (JVMS 4.4.7): no zero bytes, U+0000 as `C0 80`,
/// supplementary characters as two encoded surrogates.
#[must_use]
pub fn decode_modified_utf8(bytes: &[u8]) -> Option<String> {
    let mut units: Vec<u16> = Vec::with_capacity(bytes.len());
    let mut i = 0;
    while i < bytes.len() {
        let a = bytes[i];
        match a {
            0x01..=0x7f => {
                units.push(u16::from(a));
                i += 1;
            }
            0xc0..=0xdf => {
                let b = *bytes.get(i + 1)?;
                if b & 0xc0 != 0x80 {
                    return None;
                }
                units.push((u16::from(a & 0x1f) << 6) | u16::from(b & 0x3f));
                i += 2;
            }
            0xe0..=0xef => {
                let b = *bytes.get(i + 1)?;
                let c = *bytes.get(i + 2)?;
                if b & 0xc0 != 0x80 || c & 0xc0 != 0x80 {
                    return None;
                }
                units.push(
                    (u16::from(a & 0x0f) << 12) | (u16::from(b & 0x3f) << 6) | u16::from(c & 0x3f),
                );
                i += 3;
            }
            _ => return None,
        }
    }
    Some(
        char::decode_utf16(units)
            .map(|r| r.unwrap_or(char::REPLACEMENT_CHARACTER))
            .collect(),
    )
}

fn read_pool(r: &mut Reader<'_>) -> Result<Vec<Constant>, ClassError> {
    let count = r.u16("constant_pool_count")?;
    let mut pool = Vec::with_capacity(usize::from(count));
    pool.push(Constant::Unusable);
    let mut index: u16 = 1;
    while index < count {
        let tag = r.u8("constant pool tag")?;
        let entry = match tag {
            1 => {
                let len = r.u16("Utf8 length")?;
                let bytes = r.take(usize::from(len), "Utf8 bytes")?;
                Constant::Utf8(decode_modified_utf8(bytes).ok_or(ClassError::BadUtf8 { index })?)
            }
            3 => Constant::Integer(r.u32("Integer")?.cast_signed()),
            4 => Constant::Float(r.u32("Float")?),
            5 | 6 => {
                let hi = u64::from(r.u32("Long/Double high")?);
                let lo = u64::from(r.u32("Long/Double low")?);
                let v = (hi << 32) | lo;
                if tag == 5 {
                    Constant::Long(v.cast_signed())
                } else {
                    Constant::Double(v)
                }
            }
            7 => Constant::Class(r.u16("Class")?),
            8 => Constant::String(r.u16("String")?),
            9 => Constant::FieldRef(r.u16("Fieldref")?, r.u16("Fieldref")?),
            10 => Constant::MethodRef(r.u16("Methodref")?, r.u16("Methodref")?),
            11 => Constant::InterfaceMethodRef(
                r.u16("InterfaceMethodref")?,
                r.u16("InterfaceMethodref")?,
            ),
            12 => Constant::NameAndType(r.u16("NameAndType")?, r.u16("NameAndType")?),
            _ => return Err(ClassError::BadTag { index, tag }),
        };
        let wide = matches!(entry, Constant::Long(_) | Constant::Double(_));
        pool.push(entry);
        index += 1;
        if wide {
            if index >= count {
                return Err(ClassError::BadIndex {
                    index: index - 1,
                    want: "Long or Double with room for its second slot",
                });
            }
            pool.push(Constant::Unusable);
            index += 1;
        }
    }
    Ok(pool)
}

impl ClassFile {
    /// Parses a class file.
    ///
    /// coverage: java/classfile 45 46 47 48 49
    ///
    /// coverage: java/classfile CONSTANT_Utf8 CONSTANT_Integer CONSTANT_Float CONSTANT_Long CONSTANT_Double CONSTANT_Class CONSTANT_String CONSTANT_Fieldref CONSTANT_Methodref CONSTANT_InterfaceMethodref CONSTANT_NameAndType
    ///
    /// coverage: java/classfile Code StackMap Exceptions ConstantValue InnerClasses SourceFile LineNumberTable
    ///
    /// # Errors
    ///
    /// Any structural problem: see [`ClassError`].
    pub fn parse(data: &[u8]) -> Result<Self, ClassError> {
        let mut r = Reader { data, pos: 0 };
        if r.u32("magic")? != 0xcafe_babe {
            return Err(ClassError::BadMagic);
        }
        let minor = r.u16("minor_version")?;
        let major = r.u16("major_version")?;
        if !(MIN_MAJOR..=MAX_MAJOR).contains(&major) {
            return Err(ClassError::Version { major, minor });
        }
        let pool = read_pool(&mut r)?;
        let mut class = Self {
            minor,
            major,
            pool,
            access: 0,
            name: String::new(),
            super_name: None,
            interfaces: Vec::new(),
            fields: Vec::new(),
            methods: Vec::new(),
            source_file: None,
            inner_classes: Vec::new(),
            attributes: Vec::new(),
        };
        class.access = r.u16("access_flags")?;
        let this = r.u16("this_class")?;
        class.name = class.class_name(this)?.to_owned();
        let sup = r.u16("super_class")?;
        class.super_name = if sup == 0 {
            None
        } else {
            Some(class.class_name(sup)?.to_owned())
        };
        let n = r.u16("interfaces_count")?;
        for _ in 0..n {
            let i = r.u16("interface")?;
            let name = class.class_name(i)?.to_owned();
            class.interfaces.push(name);
        }
        let n = r.u16("fields_count")?;
        for _ in 0..n {
            let m = class.read_member(&mut r)?;
            class.fields.push(m);
        }
        let n = r.u16("methods_count")?;
        for _ in 0..n {
            let m = class.read_member(&mut r)?;
            class.methods.push(m);
        }
        let n = r.u16("attributes_count")?;
        for _ in 0..n {
            let (name, body) = class.read_attribute(&mut r)?;
            let name = name.to_owned();
            let mut b = Reader { data: body, pos: 0 };
            match name.as_str() {
                "SourceFile" => {
                    let i = b.u16("SourceFile")?;
                    class.source_file = Some(class.utf8(i)?.to_owned());
                }
                "InnerClasses" => {
                    let k = b.u16("InnerClasses count")?;
                    for _ in 0..k {
                        class.inner_classes.push(InnerClass {
                            inner: b.u16("inner_class_info")?,
                            outer: b.u16("outer_class_info")?,
                            name: b.u16("inner_name")?,
                            access: b.u16("inner_class_access_flags")?,
                        });
                    }
                }
                _ => {
                    class.attributes.push(Attribute {
                        name,
                        data: body.to_vec(),
                    });
                    continue;
                }
            }
            if b.rest() != 0 {
                return Err(ClassError::AttributeLength { name });
            }
        }
        if r.rest() != 0 {
            return Err(ClassError::TrailingBytes { count: r.rest() });
        }
        Ok(class)
    }

    /// The entry at `index`, if it exists.
    #[must_use]
    pub fn constant(&self, index: u16) -> Option<&Constant> {
        self.pool.get(usize::from(index))
    }

    /// The string of the `CONSTANT_Utf8` at `index`.
    ///
    /// # Errors
    ///
    /// The index does not name a `CONSTANT_Utf8`.
    pub fn utf8(&self, index: u16) -> Result<&str, ClassError> {
        match self.constant(index) {
            Some(Constant::Utf8(s)) => Ok(s),
            _ => Err(ClassError::BadIndex {
                index,
                want: "Utf8",
            }),
        }
    }

    /// The binary name of the `CONSTANT_Class` at `index`.
    ///
    /// # Errors
    ///
    /// The index does not name a `CONSTANT_Class` whose name is a Utf8.
    pub fn class_name(&self, index: u16) -> Result<&str, ClassError> {
        match self.constant(index) {
            Some(&Constant::Class(n)) => self.utf8(n),
            _ => Err(ClassError::BadIndex {
                index,
                want: "Class",
            }),
        }
    }

    /// The `(class, name, descriptor)` of the field or method reference at
    /// `index`.
    ///
    /// # Errors
    ///
    /// The index does not name a well-formed member reference.
    pub fn member_ref(&self, index: u16) -> Result<(&str, &str, &str), ClassError> {
        let (c, nt) = match self.constant(index) {
            Some(
                &(Constant::FieldRef(c, nt)
                | Constant::MethodRef(c, nt)
                | Constant::InterfaceMethodRef(c, nt)),
            ) => (c, nt),
            _ => {
                return Err(ClassError::BadIndex {
                    index,
                    want: "Fieldref, Methodref or InterfaceMethodref",
                });
            }
        };
        let (n, d) = match self.constant(nt) {
            Some(&Constant::NameAndType(n, d)) => (n, d),
            _ => {
                return Err(ClassError::BadIndex {
                    index: nt,
                    want: "NameAndType",
                });
            }
        };
        Ok((self.class_name(c)?, self.utf8(n)?, self.utf8(d)?))
    }

    /// Whether the class is an interface.
    #[must_use]
    pub fn is_interface(&self) -> bool {
        self.access & 0x0200 != 0
    }

    fn read_attribute<'a>(&self, r: &mut Reader<'a>) -> Result<(&str, &'a [u8]), ClassError> {
        let name_index = r.u16("attribute_name_index")?;
        let name = self.utf8(name_index)?;
        let len = r.u32("attribute_length")?;
        let body = r.take(usize::try_from(len).unwrap_or(usize::MAX), "attribute body")?;
        Ok((name, body))
    }

    fn read_member(&self, r: &mut Reader<'_>) -> Result<Member, ClassError> {
        let access = r.u16("access_flags")?;
        let name = self.utf8(r.u16("name_index")?)?.to_owned();
        let descriptor = self.utf8(r.u16("descriptor_index")?)?.to_owned();
        let mut member = Member {
            access,
            name,
            descriptor,
            code: None,
            exceptions: Vec::new(),
            constant_value: None,
            attributes: Vec::new(),
        };
        let n = r.u16("attributes_count")?;
        for _ in 0..n {
            let (name, body) = self.read_attribute(r)?;
            let mut b = Reader { data: body, pos: 0 };
            match name {
                "Code" => member.code = Some(self.read_code(&mut b)?),
                "Exceptions" => {
                    let k = b.u16("Exceptions count")?;
                    for _ in 0..k {
                        member.exceptions.push(b.u16("exception_index")?);
                    }
                }
                "ConstantValue" => member.constant_value = Some(b.u16("ConstantValue")?),
                _ => {
                    member.attributes.push(Attribute {
                        name: name.to_owned(),
                        data: body.to_vec(),
                    });
                    continue;
                }
            }
            if b.rest() != 0 {
                return Err(ClassError::AttributeLength {
                    name: name.to_owned(),
                });
            }
        }
        Ok(member)
    }

    fn read_code(&self, r: &mut Reader<'_>) -> Result<Code, ClassError> {
        let old = self.major < 45 || (self.major == 45 && self.minor < 3);
        let (max_stack, max_locals, code_len) = if old {
            (
                u16::from(r.u8("max_stack")?),
                u16::from(r.u8("max_locals")?),
                u32::from(r.u16("code_length")?),
            )
        } else {
            (
                r.u16("max_stack")?,
                r.u16("max_locals")?,
                r.u32("code_length")?,
            )
        };
        let code = r
            .take(usize::try_from(code_len).unwrap_or(usize::MAX), "code")?
            .to_vec();
        let n = r.u16("exception_table_length")?;
        let mut handlers = Vec::with_capacity(usize::from(n));
        for _ in 0..n {
            handlers.push(Handler {
                start: r.u16("start_pc")?,
                end: r.u16("end_pc")?,
                handler: r.u16("handler_pc")?,
                catch_type: r.u16("catch_type")?,
            });
        }
        let mut out = Code {
            max_stack,
            max_locals,
            code,
            handlers,
            frames: None,
            lines: Vec::new(),
            attributes: Vec::new(),
        };
        let n = r.u16("attributes_count")?;
        for _ in 0..n {
            let (name, body) = self.read_attribute(r)?;
            let mut b = Reader { data: body, pos: 0 };
            match name {
                "StackMap" => {
                    out.frames = Some(read_cldc_stack_map(&mut b, code_len)?);
                }
                "LineNumberTable" => {
                    let k = b.u16("LineNumberTable count")?;
                    for _ in 0..k {
                        out.lines.push((b.u16("start_pc")?, b.u16("line_number")?));
                    }
                }
                _ => {
                    out.attributes.push(Attribute {
                        name: name.to_owned(),
                        data: body.to_vec(),
                    });
                    continue;
                }
            }
            if b.rest() != 0 {
                return Err(ClassError::AttributeLength {
                    name: name.to_owned(),
                });
            }
        }
        Ok(out)
    }
}

fn read_vtype(r: &mut Reader<'_>) -> Result<VType, ClassError> {
    let tag = r.u8("verification_type_info")?;
    Ok(match tag {
        0 => VType::Top,
        1 => VType::Integer,
        2 => VType::Float,
        3 => VType::Double,
        4 => VType::Long,
        5 => VType::Null,
        6 => VType::UninitializedThis,
        7 => VType::Object(r.u16("Object_variable_info")?),
        8 => VType::Uninitialized(r.u16("Uninitialized_variable_info")?),
        _ => return Err(ClassError::BadFrame { tag }),
    })
}

fn read_cldc_stack_map(r: &mut Reader<'_>, code_len: u32) -> Result<Vec<Frame>, ClassError> {
    let wide = code_len > 0xffff;
    let n = r.u16("StackMap number_of_entries")?;
    let mut frames = Vec::with_capacity(usize::from(n));
    let read_count = |r: &mut Reader<'_>| -> Result<u32, ClassError> {
        if wide {
            r.u32("StackMap count")
        } else {
            Ok(u32::from(r.u16("StackMap count")?))
        }
    };
    for _ in 0..n {
        let offset = read_count(r)?;
        let nl = read_count(r)?;
        let locals = (0..nl).map(|_| read_vtype(r)).collect::<Result<_, _>>()?;
        let ns = read_count(r)?;
        let stack = (0..ns).map(|_| read_vtype(r)).collect::<Result<_, _>>()?;
        frames.push(Frame {
            offset,
            locals,
            stack,
        });
    }
    Ok(frames)
}
