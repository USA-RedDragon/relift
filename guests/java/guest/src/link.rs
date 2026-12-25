//! The build-time linker over class files: each class file made the
//! format-neutral input of `relift-jlink` ([`crate::input`]) and linked
//! there, with the class files kept for the lifter and the resolver.

use std::ops::Deref;

use relift_java_formats::class::ClassFile;

pub use relift_jlink::{
    Access, Class, Field, Method, PRIMITIVES, STATIC_MARK, Slot, element_name, field_size, flag,
    method_addr,
};

use crate::BuildError;

/// `ACC_PUBLIC`.
pub const ACC_PUBLIC: u16 = 0x0001;
/// `ACC_PRIVATE`.
pub const ACC_PRIVATE: u16 = 0x0002;
/// `ACC_PROTECTED`.
pub const ACC_PROTECTED: u16 = 0x0004;
/// `ACC_STATIC`.
pub const ACC_STATIC: u16 = 0x0008;
/// `ACC_FINAL`.
pub const ACC_FINAL: u16 = 0x0010;
/// `ACC_SUPER` of a class.
pub const ACC_SUPER: u16 = 0x0020;
/// `ACC_SYNCHRONIZED` of a method.
pub const ACC_SYNCHRONIZED: u16 = 0x0020;
/// `ACC_NATIVE`.
pub const ACC_NATIVE: u16 = 0x0100;
/// `ACC_INTERFACE`.
pub const ACC_INTERFACE: u16 = 0x0200;
/// `ACC_ABSTRACT`.
pub const ACC_ABSTRACT: u16 = 0x0400;

/// The linked program and its class files.
pub struct Program {
    linked: relift_jlink::Program,
    /// The class files, in the order [`Program::link`] took them.
    pub files: Vec<ClassFile>,
}

impl Deref for Program {
    type Target = relift_jlink::Program;

    fn deref(&self) -> &relift_jlink::Program {
        &self.linked
    }
}

impl Program {
    /// Links `files` (program and library classes) into a closed program.
    ///
    /// # Errors
    ///
    /// Two class files name one class, a superclass or interface is
    /// missing, the class hierarchy has a cycle, or a static string
    /// constant is not valid modified UTF-8.
    pub fn link(files: Vec<ClassFile>) -> Result<Program, BuildError> {
        let inputs = files
            .iter()
            .map(crate::input::class)
            .collect::<Result<Vec<_>, _>>()?;
        let linked = relift_jlink::Program::link(&inputs).map_err(|e| BuildError::Link(e.0))?;
        Ok(Program { linked, files })
    }

    /// The class file of class `id`.
    pub fn file(&self, id: u32) -> Option<&ClassFile> {
        self.classes[id as usize].source.map(|i| &self.files[i])
    }
}
