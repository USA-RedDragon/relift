//! References of DEX code resolved against the linked program, for the
//! methods of one class: type ids to classes, field ids to instance
//! offsets and static slots (with the class to initialize first when it
//! may not be ready), method ids to call targets by invoke kind, and
//! string ids to the program's string table. A reference that does not
//! resolve is a [`Link`]: the instruction throws the linkage error at run
//! time (`rl_j_throw_linkage`), as Java resolution would.

use relift_android_formats::dex::DexFile;
use relift_jlink::flag;

use crate::link::{Access, Program, STATIC_MARK, class_name, method_addr};

/// The linkage-error kinds of `rl_j_throw_linkage` (`enum rl_j_linkage`
/// of `relift/jobj.h`).
pub mod linkage {
    /// `RL_J_NO_CLASS`.
    pub const NO_CLASS: u32 = 1;
    /// `RL_J_NO_FIELD`.
    pub const NO_FIELD: u32 = 2;
    /// `RL_J_NO_METHOD`.
    pub const NO_METHOD: u32 = 3;
    /// `RL_J_ABSTRACT_METHOD`.
    pub const ABSTRACT_METHOD: u32 = 4;
    /// `RL_J_INCOMPATIBLE_CLASS_CHANGE`.
    pub const INCOMPATIBLE_CLASS_CHANGE: u32 = 5;
    /// `RL_J_INSTANTIATION`.
    pub const INSTANTIATION: u32 = 7;
}

/// A reference that does not resolve: the linkage-error kind and the id
/// of its name in the program's linkage-name table.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Link {
    /// The kind ([`linkage`]).
    pub kind: u32,
    /// The name id.
    pub name: u32,
}

/// The invoke kinds of the bytecode, in opcode order.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Invoke {
    /// `invoke-virtual`.
    Virtual,
    /// `invoke-super`.
    Super,
    /// `invoke-direct`.
    Direct,
    /// `invoke-static`.
    Static,
    /// `invoke-interface`.
    Interface,
}

impl Invoke {
    /// The kind of the invoke opcode `op` (0x6e to 0x72, 0x74 to 0x78).
    pub fn of(op: u8) -> Option<Invoke> {
        Some(match op {
            0x6e | 0x74 => Invoke::Virtual,
            0x6f | 0x75 => Invoke::Super,
            0x70 | 0x76 => Invoke::Direct,
            0x71 | 0x77 => Invoke::Static,
            0x72 | 0x78 => Invoke::Interface,
            _ => return None,
        })
    }
}

/// Where a call goes.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Target {
    /// A known method.
    Direct(u32),
    /// Vtable slot of the receiver's class.
    Virtual(u32),
    /// Slot of interface `iface` in the receiver's class.
    Interface {
        /// The interface's class id.
        iface: u32,
        /// The slot.
        slot: u32,
    },
}

/// A static field: its address in the statics (with [`STATIC_MARK`]) and
/// the class to initialize first, if it may not be ready.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct StaticField {
    /// The marked address.
    pub addr: u64,
    /// The class whose initialization comes first.
    pub init: Option<u32>,
}

/// The resolver of the methods of class `cls`, whose code is in `dex`.
pub struct Ctx<'a> {
    /// The program.
    pub p: &'a Program,
    /// The class whose methods are lifted.
    pub cls: u32,
    /// Its DEX file.
    pub dex: &'a DexFile,
}

impl Ctx<'_> {
    fn link(&self, kind: u32, s: String) -> Link {
        Link {
            kind,
            name: self.p.link_name(s),
        }
    }

    fn type_name(&self, t: u32) -> Result<&str, Link> {
        self.dex
            .types
            .get(t as usize)
            .map(String::as_str)
            .ok_or_else(|| self.link(linkage::NO_CLASS, format!("type#{t}")))
    }

    fn class_id(&self, desc: &str, whole: &str) -> Result<u32, Link> {
        let n = if desc.starts_with('[') {
            "java/lang/Object"
        } else {
            class_name(desc)
        };
        self.p
            .id(n)
            .ok_or_else(|| self.link(linkage::NO_CLASS, whole.into()))
    }

    /// Whether class `decl` is initialized whenever this class's code
    /// runs: it is this class or one of its superclasses.
    pub fn known_ready(&self, decl: u32) -> bool {
        self.p.in_chain(decl, self.cls)
    }

    /// The class (or array class) of type id `t`.
    ///
    /// # Errors
    ///
    /// The class is not in the program.
    pub fn class(&self, t: u32) -> Result<u32, Link> {
        let d = self.type_name(t)?;
        let n = class_name(d);
        self.p
            .id(n)
            .ok_or_else(|| self.link(linkage::NO_CLASS, n.into()))
    }

    /// The class of type id `t` for `new-instance`: not an interface,
    /// not abstract, not an array.
    ///
    /// # Errors
    ///
    /// The class is missing or cannot be instantiated.
    pub fn new_class(&self, t: u32) -> Result<u32, Link> {
        let c = self.class(t)?;
        let cl = &self.p.classes[c as usize];
        if cl.flags & (flag::INTERFACE | flag::ABSTRACT | flag::ARRAY | flag::PRIMITIVE) != 0 {
            return Err(self.link(linkage::INSTANTIATION, cl.name.clone()));
        }
        Ok(c)
    }

    /// The DEX names of field id `f`: class, name, type.
    pub fn field_ref(&self, f: u32) -> Option<(&str, &str, &str)> {
        let r = self.dex.field_refs.get(f as usize)?;
        Some((&r.class, &r.name, &r.type_descriptor))
    }

    fn field(&self, f: u32, want_static: bool) -> Result<(u32, relift_jlink::Field), Link> {
        let (c, n, d) = self
            .field_ref(f)
            .ok_or_else(|| self.link(linkage::NO_FIELD, format!("field#{f}")))?;
        let whole = format!("{}.{n}:{d}", class_name(c));
        let cid = self.class_id(c, &whole)?;
        match self.p.find_field(cid, n, d) {
            Some((decl, fl)) if fl.is_static == want_static => Ok((decl, fl)),
            Some(_) => Err(self.link(linkage::INCOMPATIBLE_CLASS_CHANGE, whole)),
            None => Err(self.link(linkage::NO_FIELD, whole)),
        }
    }

    /// The offset of instance field `f` in its object.
    ///
    /// # Errors
    ///
    /// The field is missing or static.
    pub fn instance_field(&self, f: u32) -> Result<u32, Link> {
        self.field(f, false).map(|(_, fl)| fl.offset)
    }

    /// Static field `f`.
    ///
    /// # Errors
    ///
    /// The field is missing or not static.
    pub fn static_field(&self, f: u32) -> Result<StaticField, Link> {
        let (decl, fl) = self.field(f, true)?;
        Ok(StaticField {
            addr: STATIC_MARK | u64::from(self.p.classes[decl as usize].statics_off + fl.offset),
            init: (!self.known_ready(decl)).then_some(decl),
        })
    }

    /// The DEX names of method id `m`: class descriptor, name, descriptor.
    pub fn method_ref(&self, m: u32) -> Option<(&str, &str, String)> {
        let r = self.dex.method_refs.get(m as usize)?;
        Some((&r.class, &r.name, r.proto.descriptor()))
    }

    /// The argument words of method id `m` (the receiver included unless
    /// `is_static`) and the result words.
    pub fn method_words(&self, m: u32, is_static: bool) -> Option<(u16, u16)> {
        let r = self.dex.method_refs.get(m as usize)?;
        let w = |d: &str| match d {
            "J" | "D" => 2u16,
            "V" => 0,
            _ => 1,
        };
        let args = r.proto.params.iter().map(|d| w(d)).sum::<u16>() + u16::from(!is_static);
        Some((args, w(&r.proto.return_type)))
    }

    /// The target of an invoke of `kind` of method id `m`, and the class
    /// to initialize first for `invoke-static`.
    ///
    /// # Errors
    ///
    /// The method does not resolve for the invoke kind.
    pub fn method(&self, kind: Invoke, m: u32) -> Result<(Target, Option<u32>), Link> {
        let (c, n, d) = self
            .method_ref(m)
            .ok_or_else(|| self.link(linkage::NO_METHOD, format!("method#{m}")))?;
        let whole = format!("{}.{n}:{d}", class_name(c));
        let cid = self.class_id(c, &whole)?;
        let p = self.p;
        let direct = |id: u32| -> Result<Target, Link> {
            if p.methods[id as usize].access.has(Access::ABSTRACT) {
                return Err(self.link(linkage::ABSTRACT_METHOD, whole.clone()));
            }
            Ok(Target::Direct(id))
        };
        let found = |start: u32| {
            p.find_method(start, n, &d)
                .ok_or_else(|| self.link(linkage::NO_METHOD, whole.clone()))
        };
        match kind {
            Invoke::Static => {
                let id = found(cid)?;
                if !p.methods[id as usize].access.has(Access::STATIC) {
                    return Err(self.link(linkage::INCOMPATIBLE_CLASS_CHANGE, whole));
                }
                let decl = p.methods[id as usize].class;
                Ok((direct(id)?, (!self.known_ready(decl)).then_some(decl)))
            }
            Invoke::Direct | Invoke::Super => {
                let start = if kind == Invoke::Super {
                    p.classes[self.cls as usize].super_.unwrap_or(cid)
                } else {
                    cid
                };
                let id = found(start)?;
                if p.methods[id as usize].access.has(Access::STATIC) {
                    return Err(self.link(linkage::INCOMPATIBLE_CLASS_CHANGE, whole));
                }
                Ok((direct(id)?, None))
            }
            Invoke::Virtual => {
                let cl = &p.classes[cid as usize];
                if cl.flags & flag::INTERFACE != 0 {
                    return Err(self.link(linkage::INCOMPATIBLE_CLASS_CHANGE, whole));
                }
                if let Some(id) = p.find_method(cid, n, &d) {
                    let md = &p.methods[id as usize];
                    if md.access.has(Access::STATIC) {
                        return Err(self.link(linkage::INCOMPATIBLE_CLASS_CHANGE, whole));
                    }
                    let fin = md.access.any(Access::PRIVATE | Access::FINAL)
                        || p.classes[md.class as usize].flags & flag::FINAL != 0;
                    if fin && !md.access.has(Access::ABSTRACT) {
                        return Ok((direct(id)?, None));
                    }
                }
                match cl.vslots.get(&(n.to_owned(), d.clone())) {
                    Some(&s) => Ok((Target::Virtual(s), None)),
                    None => Err(self.link(linkage::NO_METHOD, whole)),
                }
            }
            Invoke::Interface => {
                let cl = &p.classes[cid as usize];
                if cl.flags & flag::INTERFACE == 0 {
                    return Err(self.link(linkage::INCOMPATIBLE_CLASS_CHANGE, whole));
                }
                if let Some((iface, slot)) = p.find_iface_method(cid, n, &d) {
                    return Ok((Target::Interface { iface, slot }, None));
                }
                let obj = p.id("java/lang/Object");
                match obj.and_then(|o| p.classes[o as usize].vslots.get(&(n.to_owned(), d.clone())))
                {
                    Some(&s) => Ok((Target::Virtual(s), None)),
                    None => Err(self.link(linkage::NO_METHOD, whole)),
                }
            }
        }
    }

    /// The string-table id of string id `s`.
    ///
    /// # Errors
    ///
    /// The string is not in the program's table.
    pub fn string(&self, s: u32) -> Result<u32, Link> {
        self.dex
            .strings
            .get(s as usize)
            .and_then(|x| self.p.string_id(x))
            .ok_or_else(|| self.link(linkage::NO_CLASS, format!("string#{s}")))
    }
}

/// The address of the code of method `id` (re-exported for the lifter).
pub fn code_addr(id: u32) -> u64 {
    method_addr(id)
}
