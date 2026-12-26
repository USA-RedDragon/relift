//! The build-time linker over DEX files: each class definition made the
//! format-neutral input of `relift-jlink` ([`crate::input`]) and linked
//! there, with the DEX files kept for the lifter and the resolver.

use std::ops::Deref;

use relift_android_formats::dex::{Class as DexClass, DexFile, Method as DexMethod};

pub use relift_jlink::{
    Access, Class, Field, Method, PRIMITIVES, STATIC_MARK, Slot, field_size, flag, method_addr,
};

use crate::BuildError;

/// `ACC_PUBLIC`.
pub const ACC_PUBLIC: u32 = 0x1;
/// `ACC_PRIVATE`.
pub const ACC_PRIVATE: u32 = 0x2;
/// `ACC_PROTECTED`.
pub const ACC_PROTECTED: u32 = 0x4;
/// `ACC_STATIC`.
pub const ACC_STATIC: u32 = 0x8;
/// `ACC_FINAL`.
pub const ACC_FINAL: u32 = 0x10;
/// `ACC_SYNCHRONIZED`.
pub const ACC_SYNCHRONIZED: u32 = 0x20;
/// `ACC_NATIVE`.
pub const ACC_NATIVE: u32 = 0x100;
/// `ACC_INTERFACE`.
pub const ACC_INTERFACE: u32 = 0x200;
/// `ACC_ABSTRACT`.
pub const ACC_ABSTRACT: u32 = 0x400;
/// `ACC_DECLARED_SYNCHRONIZED`.
pub const ACC_DECLARED_SYNCHRONIZED: u32 = 0x20000;

/// The linker's class name of type descriptor `d`: `Lpkg/Cls;` is
/// `pkg/Cls`; arrays and primitives keep their descriptor.
pub fn class_name(d: &str) -> &str {
    d.strip_prefix('L')
        .and_then(|s| s.strip_suffix(';'))
        .unwrap_or(d)
}

/// The DEX name of a method, `Lpkg/Cls;->name(desc)`.
pub fn dex_name(class: &str, name: &str, desc: &str) -> String {
    if class.starts_with('[') {
        format!("{class}->{name}{desc}")
    } else {
        format!("L{class};->{name}{desc}")
    }
}

/// The linked program and its DEX files.
pub struct Program {
    linked: relift_jlink::Program,
    /// The DEX files, in the order [`Program::link`] took them.
    pub files: Vec<DexFile>,
    /// The file and class index of each linker input.
    pub defs: Vec<(usize, usize)>,
}

impl Deref for Program {
    type Target = relift_jlink::Program;

    fn deref(&self) -> &relift_jlink::Program {
        &self.linked
    }
}

impl Program {
    /// Links the classes of `files` (program and library) into a closed
    /// program.
    ///
    /// # Errors
    ///
    /// Two class definitions name one class, a superclass or interface is
    /// missing, or the class hierarchy has a cycle.
    pub fn link(files: Vec<DexFile>) -> Result<Program, BuildError> {
        let mut defs = Vec::new();
        let mut inputs = Vec::new();
        for (fi, f) in files.iter().enumerate() {
            for (ci, c) in f.classes.iter().enumerate() {
                defs.push((fi, ci));
                inputs.push(crate::input::class(f, c)?);
            }
        }
        let linked = relift_jlink::Program::link(&inputs).map_err(|e| BuildError::Link(e.0))?;
        Ok(Program {
            linked,
            files,
            defs,
        })
    }

    /// The DEX file and class definition of class `id`.
    pub fn def(&self, id: u32) -> Option<(&DexFile, &DexClass)> {
        let (f, c) = self.defs[self.classes[id as usize].source?];
        Some((&self.files[f], &self.files[f].classes[c]))
    }

    /// The DEX file, class and method of method `id`.
    pub fn method_def(&self, id: u32) -> Option<(&DexFile, &DexClass, &DexMethod)> {
        let m = &self.methods[id as usize];
        let (f, c) = self.def(m.class)?;
        Some((f, c, c.methods().nth(m.index)?))
    }

    /// The DEX name of method `id`.
    pub fn method_name(&self, id: u32) -> String {
        let m = &self.methods[id as usize];
        dex_name(&self.classes[m.class as usize].name, &m.name, &m.desc)
    }
}
