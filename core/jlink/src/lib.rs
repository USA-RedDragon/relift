//! The build-time linker of the Java object model (`runtime/cpus/jobj`),
//! shared by the guests whose code is Java bytecode of any format: the
//! class table of a closed program (its classes, the library's, the array
//! classes the code names and the primitive classes), instance and static
//! layouts, vtables, itables, method addresses, the string table and the
//! linkage-name table, from a format-neutral [`ClassInput`] per class;
//! and [`c`], the program's tables as C data.

pub mod c;

use std::cell::RefCell;
use std::collections::{BTreeMap, BTreeSet, HashMap};
use std::fmt;
use std::ops::BitOr;

/// Access flags of a class, field or method, as a set.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Hash)]
pub struct Access(u16);

impl Access {
    /// No flag.
    pub const NONE: Access = Access(0);
    /// Public.
    pub const PUBLIC: Access = Access(1 << 0);
    /// Private.
    pub const PRIVATE: Access = Access(1 << 1);
    /// Protected.
    pub const PROTECTED: Access = Access(1 << 2);
    /// Static.
    pub const STATIC: Access = Access(1 << 3);
    /// Final.
    pub const FINAL: Access = Access(1 << 4);
    /// A synchronized method.
    pub const SYNCHRONIZED: Access = Access(1 << 5);
    /// A native method.
    pub const NATIVE: Access = Access(1 << 6);
    /// An interface.
    pub const INTERFACE: Access = Access(1 << 7);
    /// Abstract.
    pub const ABSTRACT: Access = Access(1 << 8);

    /// Whether every flag of `other` is set.
    pub fn has(self, other: Access) -> bool {
        self.0 & other.0 == other.0
    }

    /// Whether any flag of `other` is set.
    pub fn any(self, other: Access) -> bool {
        self.0 & other.0 != 0
    }
}

impl BitOr for Access {
    type Output = Access;

    fn bitor(self, rhs: Access) -> Access {
        Access(self.0 | rhs.0)
    }
}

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

/// Why classes do not link.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct LinkError(pub String);

impl fmt::Display for LinkError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(&self.0)
    }
}

impl std::error::Error for LinkError {}

/// The initial value of a static field.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Value {
    /// Its bytes, little-endian, at most the field's size.
    Bytes(Vec<u8>),
    /// A string constant.
    String(String),
}

/// One field as the frontend reads it.
#[derive(Clone, Debug)]
pub struct FieldInput {
    /// The name.
    pub name: String,
    /// The descriptor.
    pub desc: String,
    /// The access flags.
    pub access: Access,
    /// The initial value of a static field (`ConstantValue` of a class
    /// file), none for zero.
    pub init: Option<Value>,
}

/// One method as the frontend reads it.
#[derive(Clone, Debug)]
pub struct MethodInput {
    /// The name.
    pub name: String,
    /// The descriptor.
    pub desc: String,
    /// The access flags.
    pub access: Access,
    /// The frame it needs, in 32-bit slots: 0 without code.
    pub frame: u32,
}

/// One class as the frontend reads it: what the linker needs, in no file
/// format.
#[derive(Clone, Debug, Default)]
pub struct ClassInput {
    /// The binary name with slashes.
    pub name: String,
    /// The superclass, none for `java/lang/Object` (and ignored for an
    /// interface).
    pub super_name: Option<String>,
    /// The interfaces it names directly.
    pub interfaces: Vec<String>,
    /// The access flags.
    pub access: Access,
    /// Its fields, in file order.
    pub fields: Vec<FieldInput>,
    /// Its methods, in file order.
    pub methods: Vec<MethodInput>,
    /// The string constants its code loads, in file order.
    pub strings: Vec<String>,
    /// The array type descriptors it names: the linker makes the class of
    /// each and of each array it holds.
    pub arrays: Vec<String>,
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
    /// The index of its [`ClassInput`] in what [`Program::link`] took,
    /// none for arrays and primitives.
    pub source: Option<usize>,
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
    /// Its index in its class input's methods.
    pub index: usize,
    /// The name.
    pub name: String,
    /// The descriptor.
    pub desc: String,
    /// The access flags.
    pub access: Access,
    /// The frame it needs, in 32-bit slots.
    pub frame: u32,
}

impl Method {
    /// Whether it has code to lift or a native.
    pub fn has_code(&self) -> bool {
        !self.access.has(Access::ABSTRACT)
    }
}

/// The linked program.
pub struct Program {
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
    /// Their initial bytes.
    pub statics_init: Vec<u8>,
    /// Static slots that start as a string constant: offset, string id.
    pub static_strings: Vec<(u32, u32)>,
}

/// `x` rounded up to a multiple of `a`, a power of two.
pub fn align(x: u32, a: u32) -> u32 {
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

/// The array types that field or method descriptor `d` names.
pub fn arrays_in(d: &str) -> Vec<&str> {
    let b = d.as_bytes();
    let mut out = Vec::new();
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
            out.push(&d[s..i]);
        } else if b[i] == b'L' {
            i += d[i..].find(';').map_or(1, |x| x + 1);
        } else {
            i += 1;
        }
    }
    out
}

/// The names of the primitive classes, in `newarray` order of the arrays.
pub const PRIMITIVES: [&str; 8] = ["Z", "B", "C", "S", "I", "J", "F", "D"];

/// The name of the primitive class of `void` (`Void.TYPE`), added after
/// [`PRIMITIVES`]; no array class has it as its element.
pub const VOID: &str = "V";

impl Program {
    /// Links `inputs` (program and library classes) into a closed program.
    ///
    /// # Errors
    ///
    /// Two inputs name one class, a superclass or interface is missing, or
    /// the class hierarchy has a cycle.
    pub fn link(inputs: &[ClassInput]) -> Result<Program, LinkError> {
        let mut p = Program {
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
        let mut order: Vec<usize> = (0..inputs.len()).collect();
        order.sort_by(|a, b| inputs[*a].name.cmp(&inputs[*b].name));
        for i in order {
            let name = inputs[i].name.clone();
            if p.by_name.contains_key(&name) {
                return Err(LinkError(format!("class {name} is given twice")));
            }
            p.add(Class {
                name,
                source: Some(i),
                ..Class::default()
            });
        }
        for n in PRIMITIVES.into_iter().chain([VOID]) {
            p.add(Class {
                name: n.into(),
                flags: flag::PRIMITIVE | flag::FINAL,
                ..Class::default()
            });
        }
        let mut arrays: BTreeSet<String> = PRIMITIVES.iter().map(|n| format!("[{n}")).collect();
        arrays.insert("[Ljava/lang/String;".into());
        for c in inputs {
            for a in &c.arrays {
                let mut n = a.as_str();
                while n.starts_with('[') {
                    arrays.insert(n.to_owned());
                    n = &n[1..];
                }
            }
        }
        for a in arrays {
            p.array(&a);
        }
        for id in 0..p.classes.len() as u32 {
            p.hierarchy(inputs, id, &mut Vec::new())?;
        }
        for id in 0..p.classes.len() as u32 {
            p.layout(inputs, id);
        }
        p.statics(inputs);
        p.assign_methods(inputs);
        for id in 0..p.classes.len() as u32 {
            p.vtable(id, &mut BTreeSet::new());
        }
        for id in 0..p.classes.len() as u32 {
            p.itables(id);
        }
        for c in inputs {
            for s in &c.strings {
                p.intern(s);
            }
        }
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

    /// The class id of `name`.
    pub fn id(&self, name: &str) -> Option<u32> {
        self.by_name.get(name).copied()
    }

    fn hierarchy(
        &mut self,
        inputs: &[ClassInput],
        id: u32,
        stack: &mut Vec<u32>,
    ) -> Result<(), LinkError> {
        let c = &self.classes[id as usize];
        if c.linked {
            return Ok(());
        }
        if stack.contains(&id) {
            return Err(LinkError(format!("class {} is its own superclass", c.name)));
        }
        if c.flags & flag::PRIMITIVE != 0 {
            self.classes[id as usize].linked = true;
            return Ok(());
        }
        stack.push(id);
        let object = self.id("java/lang/Object");
        let (super_name, direct, flags) = match c.source.map(|i| &inputs[i]) {
            Some(f) => {
                let mut fl = 0;
                if f.access.has(Access::INTERFACE) {
                    fl |= flag::INTERFACE | flag::ABSTRACT;
                }
                if f.access.has(Access::ABSTRACT) {
                    fl |= flag::ABSTRACT;
                }
                if f.access.has(Access::FINAL) {
                    fl |= flag::FINAL;
                }
                let direct = f.interfaces.clone();
                let s = if f.access.has(Access::INTERFACE) {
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
            Some(s) => Some(
                self.id(&s)
                    .ok_or_else(|| LinkError(format!("class {name}: superclass {s} is missing")))?,
            ),
            None if Some(id) != object && flags & flag::INTERFACE == 0 => {
                return Err(LinkError(format!("class {name} has no superclass")));
            }
            None => None,
        };
        let mut all: Vec<u32> = Vec::new();
        if let Some(s) = super_ {
            self.hierarchy(inputs, s, stack)?;
            all.extend(self.classes[s as usize].interfaces.iter().copied());
        }
        for d in direct {
            let did = self
                .id(&d)
                .ok_or_else(|| LinkError(format!("class {name}: interface {d} is missing")))?;
            self.hierarchy(inputs, did, stack)?;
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

    fn layout(&mut self, inputs: &[ClassInput], id: u32) {
        let c = &self.classes[id as usize];
        if c.size != 0 || c.flags & (flag::PRIMITIVE | flag::ARRAY) != 0 {
            return;
        }
        if c.flags & flag::INTERFACE != 0 {
            if c.fields.is_empty() {
                self.own_fields(inputs, id, 0);
            }
            return;
        }
        let (mut at, mut refs) = match c.super_ {
            Some(s) => {
                self.layout(inputs, s);
                let s = &self.classes[s as usize];
                (s.size, s.refs.clone())
            }
            None => (8, Vec::new()),
        };
        let fields = self.own_fields(inputs, id, at);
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

    fn own_fields(&mut self, inputs: &[ClassInput], id: u32, start: u32) -> Vec<Field> {
        let Some(f) = self.classes[id as usize].source.map(|i| &inputs[i]) else {
            return Vec::new();
        };
        let mut members: Vec<_> = f.fields.iter().collect();
        members.sort_by_key(|m| std::cmp::Reverse(field_size(&m.desc)));
        let mut at = start;
        let mut sat = 0;
        let mut out = Vec::new();
        for m in members {
            let sz = field_size(&m.desc);
            let is_static = m.access.has(Access::STATIC);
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
                desc: m.desc.clone(),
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

    fn statics(&mut self, inputs: &[ClassInput]) {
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
            let Some(fi) = c.source else { continue };
            for m in &inputs[fi].fields {
                let (Some(v), true) = (&m.init, m.access.has(Access::STATIC)) else {
                    continue;
                };
                let Some(fd) = c.fields.iter().find(|x| x.is_static && x.name == m.name) else {
                    continue;
                };
                let off = (c.statics_off + fd.offset) as usize;
                match v {
                    Value::Bytes(bytes) => init[off..off + bytes.len()].copy_from_slice(bytes),
                    Value::String(s) => strings.push((off as u32, s.clone())),
                }
            }
        }
        self.statics_init = init;
        for (off, s) in strings {
            let id = self.intern(&s);
            self.static_strings.push((off, id));
        }
    }

    fn assign_methods(&mut self, inputs: &[ClassInput]) {
        for id in 0..self.classes.len() as u32 {
            let Some(fi) = self.classes[id as usize].source else {
                continue;
            };
            let mut own = Vec::new();
            let mut clinit = None;
            let mut init0 = None;
            for (index, m) in inputs[fi].methods.iter().enumerate() {
                let mid = self.methods.len() as u32;
                self.methods.push(Method {
                    class: id,
                    index,
                    name: m.name.clone(),
                    desc: m.desc.clone(),
                    access: m.access,
                    frame: m.frame,
                });
                own.push(mid);
                if m.name == "<clinit>" {
                    clinit = Some(mid);
                }
                if m.name == "<init>" && m.desc == "()V" && m.access.has(Access::PUBLIC) {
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
                .filter(|m| !m.access.has(Access::STATIC) && !m.name.starts_with('<'))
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
            if md.access.any(Access::STATIC | Access::PRIVATE) || md.name.starts_with('<') {
                continue;
            }
            let slot = if md.access.has(Access::ABSTRACT) {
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

    /// The largest frame, in slots, of any method, at least 8.
    pub fn max_frame(&self) -> u32 {
        self.methods.iter().fold(8, |n, m| n.max(m.frame))
    }

    /// The offsets in the program's statics of every reference static.
    pub fn static_roots(&self) -> Vec<u32> {
        self.classes
            .iter()
            .flat_map(|c| c.static_refs.iter().map(move |r| c.statics_off + r))
            .collect()
    }

    /// The classes in a stable order for reports: name to id.
    pub fn sorted(&self) -> BTreeMap<&str, u32> {
        self.by_name.iter().map(|(k, v)| (k.as_str(), *v)).collect()
    }
}

#[cfg(test)]
mod tests;
