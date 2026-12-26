//! DEX class definitions as the linker's format-neutral input: access
//! flags as an [`Access`] set, `static_values` as the initial values of
//! static fields, the strings and array types the class's code names
//! (`const-string`, and the type of `new-array`, `filled-new-array`,
//! `const-class`, `check-cast`, `instance-of`), and each method's frame
//! (`registers_size`).

use relift_android_formats::dex::{CallSiteArg, Class, DexFile};
use relift_cpu_dalvik::{Operand, decode};
use relift_jlink::{Access, ClassInput, FieldInput, MethodInput, Value, arrays_in, field_size};

use crate::BuildError;
use crate::link::{
    ACC_ABSTRACT, ACC_DECLARED_SYNCHRONIZED, ACC_FINAL, ACC_INTERFACE, ACC_NATIVE, ACC_PRIVATE,
    ACC_PROTECTED, ACC_PUBLIC, ACC_STATIC, ACC_SYNCHRONIZED, class_name,
};

fn flags(access: u32, map: &[(u32, Access)]) -> Access {
    map.iter()
        .filter(|(bit, _)| access & bit != 0)
        .fold(Access::NONE, |a, (_, f)| a | *f)
}

/// The access flags of a class.
pub fn class_access(access: u32) -> Access {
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

/// The access flags of a field or method. `ACC_DECLARED_SYNCHRONIZED`
/// counts as synchronized: DEX code makes its own monitor calls.
pub fn member_access(access: u32) -> Access {
    flags(
        access,
        &[
            (ACC_PUBLIC, Access::PUBLIC),
            (ACC_PRIVATE, Access::PRIVATE),
            (ACC_PROTECTED, Access::PROTECTED),
            (ACC_STATIC, Access::STATIC),
            (ACC_FINAL, Access::FINAL),
            (ACC_SYNCHRONIZED, Access::SYNCHRONIZED),
            (ACC_DECLARED_SYNCHRONIZED, Access::SYNCHRONIZED),
            (ACC_NATIVE, Access::NATIVE),
            (ACC_ABSTRACT, Access::ABSTRACT),
        ],
    )
}

/// The initial value of a static field of descriptor `desc` from its
/// encoded value, or `None` for zero and null.
pub fn static_value(v: &CallSiteArg, desc: &str) -> Option<Value> {
    let n = field_size(desc) as usize;
    let bytes = |x: u64| Some(Value::Bytes(x.to_le_bytes()[..n].to_vec()));
    match v {
        CallSiteArg::Int(x) => bytes(*x as u64),
        CallSiteArg::Bool(b) => bytes(u64::from(*b)),
        CallSiteArg::Float(x) => bytes(u64::from(*x)),
        CallSiteArg::Double(x) => bytes(*x),
        CallSiteArg::String(s) => Some(Value::String(s.clone())),
        _ => None,
    }
}

/// The linker's input for class `c` of `dex`.
///
/// # Errors
///
/// A static value does not fit its field's type.
pub fn class(dex: &DexFile, c: &Class) -> Result<ClassInput, BuildError> {
    let name = class_name(&c.descriptor).to_owned();
    let mut fields = Vec::new();
    for (i, f) in c.static_fields.iter().enumerate() {
        let init = match c.static_values.get(i) {
            Some(CallSiteArg::String(_)) if f.type_descriptor != "Ljava/lang/String;" => {
                return Err(BuildError::Link(format!(
                    "{name}.{}: a string value for a field of type {}",
                    f.name, f.type_descriptor
                )));
            }
            Some(v) => static_value(v, &f.type_descriptor),
            None => None,
        };
        fields.push(FieldInput {
            name: f.name.clone(),
            desc: f.type_descriptor.clone(),
            access: member_access(f.access_flags),
            init,
        });
    }
    for f in &c.instance_fields {
        fields.push(FieldInput {
            name: f.name.clone(),
            desc: f.type_descriptor.clone(),
            access: member_access(f.access_flags),
            init: None,
        });
    }
    let methods: Vec<MethodInput> = c
        .methods()
        .map(|m| MethodInput {
            name: m.name.clone(),
            desc: m.proto.descriptor(),
            access: member_access(m.access_flags),
            frame: m.code.as_ref().map_or(0, |k| u32::from(k.registers)),
        })
        .collect();
    let mut strings = Vec::new();
    let mut arrays = Vec::new();
    for m in c.methods() {
        let Some(code) = &m.code else { continue };
        let mut at = 0;
        while at < code.insns.len() {
            let Ok(insn) = decode(&code.insns, at) else {
                at += 1;
                continue;
            };
            for op in &insn.operands {
                match op {
                    Operand::Index("string", i) => {
                        if let Some(s) = dex.strings.get(*i as usize) {
                            strings.push(s.clone());
                        }
                    }
                    Operand::Index("type", t) => {
                        if let Some(d) = dex.types.get(*t as usize)
                            && d.starts_with('[')
                        {
                            arrays.push(d.clone());
                        }
                    }
                    _ => {}
                }
            }
            at += insn.len.max(1) as usize;
        }
    }
    for f in fields.iter() {
        arrays.extend(arrays_in(&f.desc).into_iter().map(str::to_owned));
    }
    for m in &methods {
        arrays.extend(arrays_in(&m.desc).into_iter().map(str::to_owned));
    }
    Ok(ClassInput {
        name,
        super_name: c.superclass.as_deref().map(|s| class_name(s).to_owned()),
        interfaces: c
            .interfaces
            .iter()
            .map(|s| class_name(s).to_owned())
            .collect(),
        access: class_access(c.access_flags),
        fields,
        methods,
        strings,
        arrays,
    })
}
