//! Class files as the linker's format-neutral input: access flags as an
//! [`Access`] set, static constants (`ConstantValue`) as initial values,
//! the string constants of the pool, the array types the pool and the
//! descriptors name, and each method's frame (`max_locals + max_stack`).

use relift_java_formats::class::{ClassFile, Constant};
use relift_jlink::{Access, ClassInput, FieldInput, MethodInput, Value, arrays_in, field_size};

use crate::BuildError;
use crate::link::{
    ACC_ABSTRACT, ACC_FINAL, ACC_INTERFACE, ACC_NATIVE, ACC_PRIVATE, ACC_PROTECTED, ACC_PUBLIC,
    ACC_STATIC, ACC_SYNCHRONIZED,
};

fn flags(access: u16, map: &[(u16, Access)]) -> Access {
    map.iter()
        .filter(|(bit, _)| access & bit != 0)
        .fold(Access::NONE, |a, (_, f)| a | *f)
}

/// The access flags of a class.
pub fn class_access(access: u16) -> Access {
    flags(
        access,
        &[
            (ACC_PUBLIC, Access::PUBLIC),
            (ACC_FINAL, Access::FINAL),
            (ACC_INTERFACE, Access::INTERFACE),
            (ACC_ABSTRACT, Access::ABSTRACT),
        ],
    )
}

/// The access flags of a field or method.
pub fn member_access(access: u16) -> Access {
    flags(
        access,
        &[
            (ACC_PUBLIC, Access::PUBLIC),
            (ACC_PRIVATE, Access::PRIVATE),
            (ACC_PROTECTED, Access::PROTECTED),
            (ACC_STATIC, Access::STATIC),
            (ACC_FINAL, Access::FINAL),
            (ACC_SYNCHRONIZED, Access::SYNCHRONIZED),
            (ACC_NATIVE, Access::NATIVE),
            (ACC_ABSTRACT, Access::ABSTRACT),
        ],
    )
}

/// The linker's input for class file `f`.
///
/// # Errors
///
/// A static field's string constant is not valid modified UTF-8.
pub fn class(f: &ClassFile) -> Result<ClassInput, BuildError> {
    let mut fields = Vec::new();
    for m in &f.fields {
        let init = match (m.constant_value, m.access & ACC_STATIC != 0) {
            (Some(cv), true) => match f.constant(cv) {
                Some(Constant::Integer(v)) => Some(Value::Bytes(
                    v.to_le_bytes()[..field_size(&m.descriptor) as usize].to_vec(),
                )),
                Some(Constant::Float(v)) => Some(Value::Bytes(v.to_le_bytes().to_vec())),
                Some(Constant::Long(v)) => Some(Value::Bytes(v.to_le_bytes().to_vec())),
                Some(Constant::Double(v)) => Some(Value::Bytes(v.to_le_bytes().to_vec())),
                Some(Constant::String(u)) => Some(Value::String(
                    f.utf8(*u)
                        .map_err(|e| BuildError::Link(format!("{}.{}: {e}", f.name, m.name)))?
                        .to_owned(),
                )),
                _ => None,
            },
            _ => None,
        };
        fields.push(FieldInput {
            name: m.name.clone(),
            desc: m.descriptor.clone(),
            access: member_access(m.access),
            init,
        });
    }
    let methods = f
        .methods
        .iter()
        .map(|m| MethodInput {
            name: m.name.clone(),
            desc: m.descriptor.clone(),
            access: member_access(m.access),
            frame: m
                .code
                .as_ref()
                .map_or(0, |c| u32::from(c.max_locals) + u32::from(c.max_stack)),
        })
        .collect();
    let mut strings = Vec::new();
    let mut arrays = Vec::new();
    for c in &f.pool {
        match c {
            Constant::String(u) => {
                if let Ok(s) = f.utf8(*u) {
                    strings.push(s.to_owned());
                }
            }
            Constant::Class(u) => {
                if let Ok(n) = f.utf8(*u) {
                    arrays.push(if n.starts_with('[') {
                        format!("[{n}")
                    } else {
                        format!("[L{n};")
                    });
                }
            }
            _ => {}
        }
    }
    for m in f.fields.iter().chain(f.methods.iter()) {
        arrays.extend(arrays_in(&m.descriptor).into_iter().map(str::to_owned));
    }
    Ok(ClassInput {
        name: f.name.clone(),
        super_name: f.super_name.clone(),
        interfaces: f.interfaces.clone(),
        access: class_access(f.access),
        fields,
        methods,
        strings,
        arrays,
    })
}
