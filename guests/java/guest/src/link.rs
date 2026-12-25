//! The build-time linker: the class table of a closed program (its classes,
//! the library's, the array classes the code names and the primitive
//! classes), instance and static layouts, vtables, itables, method
//! addresses, the string table and the linkage-name table.

use std::cell::RefCell;
use std::collections::{BTreeMap, BTreeSet, HashMap};

use relift_java_formats::class::{ClassFile, Constant};

use crate::BuildError;

/// `ACC_PUBLIC`.
pub const ACC_PUBLIC: u16 = 0x0001;
/// `ACC_PRIVATE`.
pub const ACC_PRIVATE: u16 = 0x0002;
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

/// `enum rl_j_class_flag` of `jobj.h`.
pub mod flag {
    /// An interface.
    pub const INTERFACE: u32 = 1 << 0;
    /// An abstract class.
    pub const ABSTRACT: u32 = 1 << 1;
    /// A final class.
    pub const FINAL: u32 = 1 << 2;
    /// An array class.
    pub const ARRAY: u32 = 1 << 3;
    /// A primitive class.
    pub const PRIMITIVE: u32 = 1 << 4;
    /// Instances or elements hold references.
    pub const REFS: u32 = 1 << 5;
    /// A weak reference class.
    pub const WEAK: u32 = 1 << 6;
    /// A class with a static initializer.
    pub const CLINIT: u32 = 1 << 8;
}

/// The bit that marks a static field's address: the low bits are the
/// field's offset in the program's statics, which the runtime places.
pub const STATIC_MARK: u64 = 1 << 53;

/// The address of the code of method `id`.
pub fn method_addr(id: u32) -> u64 {
    (u64::from(id) + 1) << 20
}

/// One field of a class.
#[derive(Clone, Debug)]
pub struct Field {
    /// The name.
    pub name: String,
    /// The descriptor.
    pub desc: String,
    /// The byte offset: from the object for an instance field, from the
    /// class's statics for a static one.
    pub offset: u32,
    /// Whether it is static.
    pub is_static: bool,
}

/// One slot of a vtable or itable.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Slot {
    /// The method of this id.
    Method(u32),
    /// No implementation: `AbstractMethodError`.
    Abstract,
}

/// A class of the table.
#[derive(Clone, Debug, Default)]
pub struct Class {
    /// The binary name with slashes.
    pub name: String,
    /// The index of its class file, none for arrays and primitives.
    pub file: Option<usize>,
    /// `rl_j_class_flag` bits.
    pub flags: u32,
    /// The superclass.
    pub super_: Option<u32>,
    /// Every interface it implements, its superclasses' included.
    pub interfaces: Vec<u32>,
    /// Instance size, header included.
    pub size: u32,
    /// Its own fields.
    pub fields: Vec<Field>,
    /// Offsets of every reference field of an instance.
    pub refs: Vec<u32>,
    /// Where its statics start in the program's statics.
    pub statics_off: u32,
    /// Bytes of its statics.
    pub statics_size: u32,
    /// Offsets of its reference statics, from its statics.
    pub static_refs: Vec<u32>,
    /// The vtable.
    pub vtable: Vec<Slot>,
    /// The vtable slot of each `(name, descriptor)`.
    pub vslots: HashMap<(String, String), u32>,
    /// Per entry of `interfaces`, the code of each of the interface's
    /// methods.
    pub itables: Vec<Vec<Slot>>,
    /// An interface's own methods, in slot order.
    pub islots: Vec<(String, String)>,
    /// Its own methods, by id.
    pub methods: Vec<u32>,
    /// An array's element class and size in bytes.
    pub element: Option<u32>,
    /// The element size.
    pub element_size: u32,
    /// `<clinit>`, by method id.
    pub clinit: Option<u32>,
    /// The public no-argument constructor, by method id.
    pub init0: Option<u32>,
    linked: bool,
}

/// A method with code, or native, or abstract.
#[derive(Clone, Debug)]
pub struct Method {
    /// Its class.
    pub class: u32,
    /// Its index in the class file's methods.
    pub index: usize,
    /// The name.
    pub name: String,
    /// The descriptor.
    pub desc: String,
    /// The access flags.
    pub access: u16,
}

impl Method {
    /// Whether it has code to lift or a native.
    pub fn has_code(&self) -> bool {
        self.access & ACC_ABSTRACT == 0
    }
}

/// The linked program.
pub struct Program {
    /// The class files.
    pub files: Vec<ClassFile>,
    /// The class table.
    pub classes: Vec<Class>,
    /// Class ids by name.
    pub by_name: HashMap<String, u32>,
    /// Every method.
    pub methods: Vec<Method>,
    /// The string constants, by id.
    pub strings: Vec<String>,
    string_ids: HashMap<String, u32>,
    names: RefCell<(Vec<String>, HashMap<String, u32>)>,
    /// Bytes of the statics of every class.
    pub statics_size: u32,
    /// Their initial bytes (`ConstantValue` attributes).
    pub statics_init: Vec<u8>,
    /// Static slots that start as a string constant: offset, string id.
    pub static_strings: Vec<(u32, u32)>,
}

fn align(x: u32, a: u32) -> u32 {
    (x + a - 1) & !(a - 1)
}

/// The bytes a field of descriptor `d` takes.
pub fn field_size(d: &str) -> u32 {
    match d.as_bytes().first() {
        Some(b'Z' | b'B') => 1,
        Some(b'C' | b'S') => 2,
        Some(b'J' | b'D') => 8,
        _ => 4,
    }
}

fn is_ref(d: &str) -> bool {
    matches!(d.as_bytes().first(), Some(b'L' | b'['))
}

/// The element class name of array class `a`.
pub fn element_name(a: &str) -> Option<&str> {
    let e = a.strip_prefix('[')?;
    Some(match e.as_bytes().first()? {
        b'L' => e.strip_prefix('L')?.strip_suffix(';')?,
        _ => e,
    })
}

/// The names of the primitive classes, in `newarray` order of the arrays.
pub const PRIMITIVES: [&str; 8] = ["Z", "B", "C", "S", "I", "J", "F", "D"];

impl Program {
    /// Links `files` (program and library classes) into a closed program.
    ///
    /// # Errors
    ///
    /// Two class files name one class, a superclass or interface is
    /// missing, or the class hierarchy has a cycle.
    pub fn link(files: Vec<ClassFile>) -> Result<Program, BuildError> {
        let mut p = Program {
            files,
            classes: Vec::new(),
            by_name: HashMap::new(),
            methods: Vec::new(),
            strings: Vec::new(),
            string_ids: HashMap::new(),
            names: RefCell::new((Vec::new(), HashMap::new())),
            statics_size: 0,
            statics_init: Vec::new(),
            static_strings: Vec::new(),
        };
        let mut order: Vec<usize> = (0..p.files.len()).collect();
        order.sort_by(|a, b| p.files[*a].name.cmp(&p.files[*b].name));
        for i in order {
            let name = p.files[i].name.clone();
            if p.by_name.contains_key(&name) {
                return Err(BuildError::Link(format!("class {name} is given twice")));
            }
            p.add(Class {
                name,
                file: Some(i),
                ..Class::default()
            });
        }
        for n in PRIMITIVES {
            p.add(Class {
                name: n.into(),
                flags: flag::PRIMITIVE | flag::FINAL,
                ..Class::default()
            });
        }
        let mut arrays: BTreeSet<String> = PRIMITIVES.iter().map(|n| format!("[{n}")).collect();
        arrays.insert("[Ljava/lang/String;".into());
        for f in &p.files {
            scan_arrays(f, &mut arrays);
        }
        for a in arrays {
            p.array(&a);
        }
        for id in 0..p.classes.len() as u32 {
            p.hierarchy(id, &mut Vec::new())?;
        }
        for id in 0..p.classes.len() as u32 {
            p.layout(id);
        }
        p.statics()?;
        p.assign_methods();
        for id in 0..p.classes.len() as u32 {
            p.vtable(id, &mut BTreeSet::new());
        }
        for id in 0..p.classes.len() as u32 {
            p.itables(id);
        }
        p.collect_strings();
        Ok(p)
    }

    fn add(&mut self, c: Class) -> u32 {
        let id = self.classes.len() as u32;
        self.by_name.insert(c.name.clone(), id);
        self.classes.push(c);
        id
    }

    fn array(&mut self, a: &str) -> Option<u32> {
        if let Some(&id) = self.by_name.get(a) {
            return Some(id);
        }
        let e = element_name(a)?;
        let eid = if e.starts_with('[') {
            self.array(e)?
        } else {
            *self.by_name.get(e)?
        };
        let prim = self.classes[eid as usize].flags & flag::PRIMITIVE != 0;
        let size = if prim { field_size(e) } else { 4 };
        Some(self.add(Class {
            name: a.into(),
            flags: flag::ARRAY | flag::FINAL | if prim { 0 } else { flag::REFS },
            element: Some(eid),
            element_size: size,
            ..Class::default()
        }))
    }

    /// The class file of class `id`.
    pub fn file(&self, id: u32) -> Option<&ClassFile> {
        self.classes[id as usize].file.map(|i| &self.files[i])
    }

    /// The class id of `name`.
    pub fn id(&self, name: &str) -> Option<u32> {
        self.by_name.get(name).copied()
    }

    fn hierarchy(&mut self, id: u32, stack: &mut Vec<u32>) -> Result<(), BuildError> {
        let c = &self.classes[id as usize];
        if c.linked {
            return Ok(());
        }
        if stack.contains(&id) {
            return Err(BuildError::Link(format!(
                "class {} is its own superclass",
                c.name
            )));
        }
        if c.flags & flag::PRIMITIVE != 0 {
            self.classes[id as usize].linked = true;
            return Ok(());
        }
        stack.push(id);
        let object = self.id("java/lang/Object");
        let (super_name, direct, flags) = match self.file(id) {
            Some(f) => {
                let mut fl = 0;
                if f.access & ACC_INTERFACE != 0 {
                    fl |= flag::INTERFACE | flag::ABSTRACT;
                }
                if f.access & ACC_ABSTRACT != 0 {
                    fl |= flag::ABSTRACT;
                }
                if f.access & ACC_FINAL != 0 {
                    fl |= flag::FINAL;
                }
                let direct = f.interfaces.clone();
                let s = if f.access & ACC_INTERFACE != 0 {
                    None
                } else {
                    f.super_name.clone()
                };
                (s, direct, fl)
            }
            None => (
                Some("java/lang/Object".into()),
                ["java/lang/Cloneable", "java/io/Serializable"]
                    .iter()
                    .filter(|n| self.by_name.contains_key(**n))
                    .map(|n| n.to_string())
                    .collect(),
                0,
            ),
        };
        let name = self.classes[id as usize].name.clone();
        let super_ = match super_name {
            Some(s) => Some(self.id(&s).ok_or_else(|| {
                BuildError::Link(format!("class {name}: superclass {s} is missing"))
            })?),
            None if Some(id) != object && flags & flag::INTERFACE == 0 => {
                return Err(BuildError::Link(format!("class {name} has no superclass")));
            }
            None => None,
        };
        let mut all: Vec<u32> = Vec::new();
        if let Some(s) = super_ {
            self.hierarchy(s, stack)?;
            all.extend(self.classes[s as usize].interfaces.iter().copied());
        }
        for d in direct {
            let did = self.id(&d).ok_or_else(|| {
                BuildError::Link(format!("class {name}: interface {d} is missing"))
            })?;
            self.hierarchy(did, stack)?;
            let sub = self.classes[did as usize].interfaces.clone();
            for i in std::iter::once(did).chain(sub) {
                if !all.contains(&i) {
                    all.push(i);
                }
            }
        }
        stack.pop();
        let c = &mut self.classes[id as usize];
        c.flags |= flags;
        c.super_ = super_;
        c.interfaces = all;
        c.linked = true;
        Ok(())
    }

    fn layout(&mut self, id: u32) {
        let c = &self.classes[id as usize];
        if c.size != 0 || c.flags & (flag::PRIMITIVE | flag::ARRAY) != 0 {
            return;
        }
        if c.flags & flag::INTERFACE != 0 {
            if c.fields.is_empty() {
                self.own_fields(id, 0);
            }
            return;
        }
        let (mut at, mut refs) = match c.super_ {
            Some(s) => {
                self.layout(s);
                let s = &self.classes[s as usize];
                (s.size, s.refs.clone())
            }
            None => (8, Vec::new()),
        };
        let fields = self.own_fields(id, at);
        for f in &fields {
            if !f.is_static {
                at = at.max(f.offset + field_size(&f.desc));
                if is_ref(&f.desc) {
                    refs.push(f.offset);
                }
            }
        }
        let c = &mut self.classes[id as usize];
        c.size = at;
        c.refs = refs;
        if !c.refs.is_empty() {
            c.flags |= flag::REFS;
        }
    }

    fn own_fields(&mut self, id: u32, start: u32) -> Vec<Field> {
        let Some(f) = self.file(id) else {
            return Vec::new();
        };
        let mut members: Vec<_> = f.fields.iter().collect();
        members.sort_by_key(|m| std::cmp::Reverse(field_size(&m.descriptor)));
        let mut at = start;
        let mut sat = 0;
        let mut out = Vec::new();
        for m in members {
            let sz = field_size(&m.descriptor);
            let is_static = m.access & ACC_STATIC != 0;
            let off = if is_static {
                sat = align(sat, sz);
                sat += sz;
                sat - sz
            } else {
                at = align(at, sz);
                at += sz;
                at - sz
            };
            out.push(Field {
                name: m.name.clone(),
                desc: m.descriptor.clone(),
                offset: off,
                is_static,
            });
        }
        let c = &mut self.classes[id as usize];
        c.fields = out.clone();
        c.statics_size = sat;
        c.static_refs = out
            .iter()
            .filter(|f| f.is_static && is_ref(&f.desc))
            .map(|f| f.offset)
            .collect();
        out
    }

    fn statics(&mut self) -> Result<(), BuildError> {
        let mut at = 0u32;
        for id in 0..self.classes.len() {
            let c = &mut self.classes[id];
            at = align(at, 8);
            c.statics_off = at;
            at += c.statics_size;
        }
        self.statics_size = align(at.max(8), 8);
        let mut init = vec![0u8; self.statics_size as usize];
        let mut strings = Vec::new();
        for c in &self.classes {
            let Some(fi) = c.file else { continue };
            let f = &self.files[fi];
            for m in &f.fields {
                let (Some(cv), true) = (m.constant_value, m.access & ACC_STATIC != 0) else {
                    continue;
                };
                let Some(fd) = c.fields.iter().find(|x| x.is_static && x.name == m.name) else {
                    continue;
                };
                let off = (c.statics_off + fd.offset) as usize;
                let bytes: Vec<u8> = match f.constant(cv) {
                    Some(Constant::Integer(v)) => {
                        v.to_le_bytes()[..field_size(&m.descriptor) as usize].to_vec()
                    }
                    Some(Constant::Float(v)) => v.to_le_bytes().to_vec(),
                    Some(Constant::Long(v)) => v.to_le_bytes().to_vec(),
                    Some(Constant::Double(v)) => v.to_le_bytes().to_vec(),
                    Some(Constant::String(u)) => {
                        let s = f
                            .utf8(*u)
                            .map_err(|e| BuildError::Link(format!("{}.{}: {e}", c.name, m.name)))?;
                        strings.push((off as u32, s.to_owned()));
                        continue;
                    }
                    _ => continue,
                };
                init[off..off + bytes.len()].copy_from_slice(&bytes);
            }
        }
        self.statics_init = init;
        for (off, s) in strings {
            let id = self.intern(&s);
            self.static_strings.push((off, id));
        }
        Ok(())
    }

    fn assign_methods(&mut self) {
        for id in 0..self.classes.len() as u32 {
            let Some(fi) = self.classes[id as usize].file else {
                continue;
            };
            let mut own = Vec::new();
            let mut clinit = None;
            let mut init0 = None;
            for (index, m) in self.files[fi].methods.iter().enumerate() {
                let mid = self.methods.len() as u32;
                self.methods.push(Method {
                    class: id,
                    index,
                    name: m.name.clone(),
                    desc: m.descriptor.clone(),
                    access: m.access,
                });
                own.push(mid);
                if m.name == "<clinit>" {
                    clinit = Some(mid);
                }
                if m.name == "<init>" && m.descriptor == "()V" && m.access & ACC_PUBLIC != 0 {
                    init0 = Some(mid);
                }
            }
            let c = &mut self.classes[id as usize];
            c.methods = own;
            c.clinit = clinit;
            if clinit.is_some() {
                c.flags |= flag::CLINIT;
            }
            if c.flags & (flag::ABSTRACT | flag::INTERFACE) == 0 {
                c.init0 = init0;
            }
        }
    }

    fn vtable(&mut self, id: u32, done: &mut BTreeSet<u32>) {
        if !done.insert(id) {
            return;
        }
        let c = &self.classes[id as usize];
        if c.flags & flag::PRIMITIVE != 0 {
            return;
        }
        if c.flags & flag::INTERFACE != 0 {
            let slots: Vec<(String, String)> = c
                .methods
                .iter()
                .map(|m| &self.methods[*m as usize])
                .filter(|m| m.access & ACC_STATIC == 0 && !m.name.starts_with('<'))
                .map(|m| (m.name.clone(), m.desc.clone()))
                .collect();
            self.classes[id as usize].islots = slots;
            return;
        }
        let (mut vt, mut vs) = match c.super_ {
            Some(s) => {
                self.vtable(s, done);
                let s = &self.classes[s as usize];
                (s.vtable.clone(), s.vslots.clone())
            }
            None => (Vec::new(), HashMap::new()),
        };
        let c = &self.classes[id as usize];
        for &m in &c.methods {
            let md = &self.methods[m as usize];
            if md.access & (ACC_STATIC | ACC_PRIVATE) != 0 || md.name.starts_with('<') {
                continue;
            }
            let slot = if md.access & ACC_ABSTRACT != 0 {
                Slot::Abstract
            } else {
                Slot::Method(m)
            };
            let key = (md.name.clone(), md.desc.clone());
            match vs.get(&key) {
                Some(&s) => vt[s as usize] = slot,
                None => {
                    vs.insert(key, vt.len() as u32);
                    vt.push(slot);
                }
            }
        }
        let ifaces = c.interfaces.clone();
        for i in ifaces {
            self.vtable(i, done);
            for key in self.classes[i as usize].islots.clone() {
                if let std::collections::hash_map::Entry::Vacant(v) = vs.entry(key) {
                    v.insert(vt.len() as u32);
                    vt.push(Slot::Abstract);
                }
            }
        }
        let c = &mut self.classes[id as usize];
        c.vtable = vt;
        c.vslots = vs;
    }

    fn itables(&mut self, id: u32) {
        let c = &self.classes[id as usize];
        if c.flags & (flag::INTERFACE | flag::PRIMITIVE) != 0 {
            return;
        }
        let mut its = Vec::new();
        for &i in &c.interfaces {
            let slots = self.classes[i as usize]
                .islots
                .iter()
                .map(|k| match c.vslots.get(k) {
                    Some(&s) => c.vtable[s as usize],
                    None => Slot::Abstract,
                })
                .collect();
            its.push(slots);
        }
        self.classes[id as usize].itables = its;
    }

    fn collect_strings(&mut self) {
        let mut all = Vec::new();
        for f in &self.files {
            for c in &f.pool {
                if let Constant::String(u) = c
                    && let Ok(s) = f.utf8(*u)
                {
                    all.push(s.to_owned());
                }
            }
        }
        for s in all {
            self.intern(&s);
        }
    }

    fn intern(&mut self, s: &str) -> u32 {
        if let Some(&id) = self.string_ids.get(s) {
            return id;
        }
        let id = self.strings.len() as u32;
        self.strings.push(s.into());
        self.string_ids.insert(s.into(), id);
        id
    }

    /// The id of string constant `s`.
    pub fn string_id(&self, s: &str) -> Option<u32> {
        self.string_ids.get(s).copied()
    }

    /// The id of linkage name `s` (`"pkg/Cls.name:desc"`) in the name
    /// table, added when new.
    pub fn link_name(&self, s: String) -> u32 {
        let mut n = self.names.borrow_mut();
        if let Some(&id) = n.1.get(&s) {
            return id;
        }
        let id = n.0.len() as u32;
        n.0.push(s.clone());
        n.1.insert(s, id);
        id
    }

    /// The linkage-name table.
    pub fn link_names(&self) -> Vec<String> {
        self.names.borrow().0.clone()
    }

    /// Whether class `a` is `b` or one of its superclasses.
    pub fn in_chain(&self, a: u32, b: u32) -> bool {
        let mut c = Some(b);
        while let Some(x) = c {
            if x == a {
                return true;
            }
            c = self.classes[x as usize].super_;
        }
        false
    }

    /// The method `name` `desc` that class `id` or its nearest superclass
    /// declares.
    pub fn find_method(&self, id: u32, name: &str, desc: &str) -> Option<u32> {
        let mut c = Some(id);
        while let Some(x) = c {
            let cl = &self.classes[x as usize];
            for &m in &cl.methods {
                let md = &self.methods[m as usize];
                if md.name == name && md.desc == desc {
                    return Some(m);
                }
            }
            c = cl.super_;
        }
        None
    }

    /// The `(interface, slot)` of interface method `name` `desc` of
    /// interface `id` or one of its superinterfaces.
    pub fn find_iface_method(&self, id: u32, name: &str, desc: &str) -> Option<(u32, u32)> {
        let c = &self.classes[id as usize];
        for i in std::iter::once(id).chain(c.interfaces.iter().copied()) {
            let ic = &self.classes[i as usize];
            if let Some(s) = ic.islots.iter().position(|(n, d)| n == name && d == desc) {
                return Some((i, s as u32));
            }
        }
        None
    }

    /// The field `name` `desc` of class `id`, its superinterfaces or
    /// superclasses: the declaring class and the field.
    pub fn find_field(&self, id: u32, name: &str, desc: &str) -> Option<(u32, Field)> {
        let mut c = Some(id);
        while let Some(x) = c {
            let cl = &self.classes[x as usize];
            if let Some(f) = cl.fields.iter().find(|f| f.name == name && f.desc == desc) {
                return Some((x, f.clone()));
            }
            for &i in &cl.interfaces {
                let ic = &self.classes[i as usize];
                if let Some(f) = ic.fields.iter().find(|f| f.name == name && f.desc == desc) {
                    return Some((i, f.clone()));
                }
            }
            c = cl.super_;
        }
        None
    }

    /// The offset of instance field `name` of class `cls` (by name only).
    pub fn field_offset(&self, cls: &str, name: &str) -> u32 {
        let Some(id) = self.id(cls) else { return 0 };
        self.classes[id as usize]
            .fields
            .iter()
            .find(|f| f.name == name && !f.is_static)
            .map_or(0, |f| f.offset)
    }

    /// The largest frame, in slots, of any method.
    pub fn max_frame(&self) -> u32 {
        let mut n = 8u32;
        for m in &self.methods {
            let f = &self.files[self.classes[m.class as usize].file.unwrap_or(0)];
            if let Some(code) = &f.methods[m.index].code {
                n = n.max(u32::from(code.max_locals) + u32::from(code.max_stack));
            }
        }
        n
    }

    /// The classes in a stable order for reports: name to id.
    pub fn sorted(&self) -> BTreeMap<&str, u32> {
        self.by_name.iter().map(|(k, v)| (k.as_str(), *v)).collect()
    }
}

fn scan_arrays(f: &ClassFile, out: &mut BTreeSet<String>) {
    let mut add = |n: &str| {
        let mut n = n.to_owned();
        while n.starts_with('[') {
            out.insert(n.clone());
            n = n[1..].into();
        }
    };
    for c in &f.pool {
        if let Constant::Class(u) = c
            && let Ok(n) = f.utf8(*u)
        {
            if n.starts_with('[') {
                add(&format!("[{n}"));
            } else {
                add(&format!("[L{n};"));
            }
        }
    }
    for m in f.fields.iter().chain(f.methods.iter()) {
        let d = &m.descriptor;
        let b = d.as_bytes();
        let mut i = 0;
        while i < b.len() {
            if b[i] == b'[' {
                let s = i;
                while i < b.len() && b[i] == b'[' {
                    i += 1;
                }
                if i < b.len() && b[i] == b'L' {
                    i += d[i..].find(';').map_or(0, |x| x + 1);
                } else {
                    i += 1;
                }
                add(&d[s..i]);
            } else if b[i] == b'L' {
                i += d[i..].find(';').map_or(1, |x| x + 1);
            } else {
                i += 1;
            }
        }
    }
}
