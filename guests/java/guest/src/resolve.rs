//! cpus/jvm's [`Pool`] and [`Resolver`] over the linked program, for the
//! methods of one class.

use relift_cpu_jvm::{
    Const, InitAt, Invoke, Link, Pool, Resolver, Sig, StaticField, Target, Type, linkage,
};
use relift_java_formats::class::{ClassFile, Constant};

use crate::link::{
    ACC_ABSTRACT, ACC_FINAL, ACC_PRIVATE, ACC_STATIC, ACC_SUPER, PRIMITIVES, Program, STATIC_MARK,
    Slot, flag, method_addr,
};

/// The resolver of the methods of class `cls`.
pub struct Ctx<'a> {
    /// The program.
    pub p: &'a Program,
    /// The class whose methods are lifted.
    pub cls: u32,
    /// Its class file.
    pub file: &'a ClassFile,
}

impl Ctx<'_> {
    fn link(&self, kind: u32, s: String) -> Link {
        Link {
            kind,
            name: self.p.link_name(s),
        }
    }

    fn member(&self, i: u16) -> Result<(String, String, String), Link> {
        match self.file.member_ref(i) {
            Ok((c, n, d)) => Ok((c.into(), n.into(), d.into())),
            Err(_) => Err(self.link(linkage::NO_FIELD, format!("#{i}"))),
        }
    }

    fn class_id(&self, name: &str, whole: &str) -> Result<u32, Link> {
        let n = if name.starts_with('[') {
            "java/lang/Object"
        } else {
            name
        };
        self.p
            .id(n)
            .ok_or_else(|| self.link(linkage::NO_CLASS, whole.into()))
    }

    fn known_ready(&self, decl: u32) -> bool {
        self.p.in_chain(decl, self.cls)
    }

    fn static_method(&self, i: u16) -> Result<u32, Link> {
        let (c, n, d) = self.member(i)?;
        let whole = format!("{c}.{n}:{d}");
        let cid = self.class_id(&c, &whole)?;
        let m = self
            .p
            .find_method(cid, &n, &d)
            .ok_or_else(|| self.link(linkage::NO_METHOD, whole.clone()))?;
        if self.p.methods[m as usize].access & ACC_STATIC == 0 {
            return Err(self.link(linkage::INCOMPATIBLE_CLASS_CHANGE, whole));
        }
        Ok(m)
    }
}

impl Pool for Ctx<'_> {
    fn constant(&self, index: u16) -> Option<Const> {
        Some(match self.file.constant(index)? {
            Constant::Integer(x) => Const::Int(*x),
            Constant::Float(x) => Const::Float(*x),
            Constant::Long(x) => Const::Long(*x),
            Constant::Double(x) => Const::Double(*x),
            Constant::String(_) => Const::String,
            Constant::Class(_) => Const::Class,
            _ => return None,
        })
    }

    fn field_type(&self, index: u16) -> Option<Type> {
        let (_, _, d) = self.file.member_ref(index).ok()?;
        Type::parse(d)
    }

    fn method_sig(&self, index: u16) -> Option<Sig> {
        let (_, _, d) = self.file.member_ref(index).ok()?;
        Sig::parse(d)
    }
}

impl Resolver for Ctx<'_> {
    fn class(&self, index: u16) -> Result<u32, Link> {
        let n = self
            .file
            .class_name(index)
            .map_err(|_| self.link(linkage::NO_CLASS, format!("#{index}")))?;
        self.p
            .id(n)
            .ok_or_else(|| self.link(linkage::NO_CLASS, n.into()))
    }

    fn array_class(&self, index: u16) -> Result<u32, Link> {
        let n = self
            .file
            .class_name(index)
            .map_err(|_| self.link(linkage::NO_CLASS, format!("#{index}")))?;
        let a = if n.starts_with('[') {
            format!("[{n}")
        } else {
            format!("[L{n};")
        };
        self.p
            .id(&a)
            .ok_or_else(|| self.link(linkage::NO_CLASS, n.into()))
    }

    fn primitive_array(&self, atype: u8) -> Result<u32, Link> {
        let n = match atype {
            4 => PRIMITIVES[0],
            5 => PRIMITIVES[2],
            6 => PRIMITIVES[6],
            7 => PRIMITIVES[7],
            8 => PRIMITIVES[1],
            9 => PRIMITIVES[3],
            10 => PRIMITIVES[4],
            11 => PRIMITIVES[5],
            _ => return Err(self.link(linkage::NO_CLASS, format!("newarray {atype}"))),
        };
        self.p
            .id(&format!("[{n}"))
            .ok_or_else(|| self.link(linkage::NO_CLASS, format!("[{n}")))
    }

    fn instance_field(&self, index: u16) -> Result<u32, Link> {
        let (c, n, d) = self.member(index)?;
        let whole = format!("{c}.{n}:{d}");
        let cid = self.class_id(&c, &whole)?;
        match self.p.find_field(cid, &n, &d) {
            Some((_, f)) if !f.is_static => Ok(f.offset),
            Some(_) => Err(self.link(linkage::INCOMPATIBLE_CLASS_CHANGE, whole)),
            None => Err(self.link(linkage::NO_FIELD, whole)),
        }
    }

    fn static_field(&self, index: u16) -> Result<StaticField, Link> {
        let (c, n, d) = self.member(index)?;
        let whole = format!("{c}.{n}:{d}");
        let cid = self.class_id(&c, &whole)?;
        match self.p.find_field(cid, &n, &d) {
            Some((decl, f)) if f.is_static => Ok(StaticField {
                addr: STATIC_MARK | u64::from(self.p.classes[decl as usize].statics_off + f.offset),
                init: (!self.known_ready(decl)).then_some(decl),
            }),
            Some(_) => Err(self.link(linkage::INCOMPATIBLE_CLASS_CHANGE, whole)),
            None => Err(self.link(linkage::NO_FIELD, whole)),
        }
    }

    fn method(&self, kind: Invoke, index: u16) -> Result<Target, Link> {
        let (c, n, d) = self.member(index)?;
        let whole = format!("{c}.{n}:{d}");
        let cid = self.class_id(&c, &whole)?;
        let p = self.p;
        let direct = |m: u32| -> Result<Target, Link> {
            if p.methods[m as usize].access & ACC_ABSTRACT != 0 {
                return Err(self.link(linkage::ABSTRACT_METHOD, whole.clone()));
            }
            Ok(Target::Direct(method_addr(m)))
        };
        match kind {
            Invoke::Static => direct(self.static_method(index)?),
            Invoke::Special => {
                let start = if n != "<init>"
                    && cid != self.cls
                    && p.in_chain(cid, self.cls)
                    && self.file.access & ACC_SUPER != 0
                {
                    p.classes[self.cls as usize].super_.unwrap_or(cid)
                } else {
                    cid
                };
                let m = p
                    .find_method(start, &n, &d)
                    .ok_or_else(|| self.link(linkage::NO_METHOD, whole.clone()))?;
                if p.methods[m as usize].access & ACC_STATIC != 0 {
                    return Err(self.link(linkage::INCOMPATIBLE_CLASS_CHANGE, whole.clone()));
                }
                direct(m)
            }
            Invoke::Virtual => {
                let cl = &p.classes[cid as usize];
                if cl.flags & flag::INTERFACE != 0 {
                    return Err(self.link(linkage::INCOMPATIBLE_CLASS_CHANGE, whole));
                }
                let decl = p.find_method(cid, &n, &d);
                if let Some(m) = decl {
                    let md = &p.methods[m as usize];
                    if md.access & ACC_STATIC != 0 {
                        return Err(self.link(linkage::INCOMPATIBLE_CLASS_CHANGE, whole));
                    }
                    let fin = md.access & (ACC_PRIVATE | ACC_FINAL) != 0
                        || p.classes[md.class as usize].flags & flag::FINAL != 0;
                    if fin && md.access & ACC_ABSTRACT == 0 {
                        return direct(m);
                    }
                }
                match cl.vslots.get(&(n.clone(), d.clone())) {
                    Some(&s) => Ok(Target::Virtual(s)),
                    None => Err(self.link(linkage::NO_METHOD, whole)),
                }
            }
            Invoke::Interface => {
                let cl = &p.classes[cid as usize];
                if cl.flags & flag::INTERFACE == 0 {
                    return Err(self.link(linkage::INCOMPATIBLE_CLASS_CHANGE, whole));
                }
                if let Some((iface, slot)) = p.find_iface_method(cid, &n, &d) {
                    return Ok(Target::Interface { iface, slot });
                }
                let obj = p.id("java/lang/Object");
                match obj.and_then(|o| p.classes[o as usize].vslots.get(&(n.clone(), d.clone()))) {
                    Some(&s) => Ok(Target::Virtual(s)),
                    None => Err(self.link(linkage::NO_METHOD, whole)),
                }
            }
        }
    }

    fn string(&self, index: u16) -> Result<u32, Link> {
        let s = match self.file.constant(index) {
            Some(Constant::String(u)) => self.file.utf8(*u).ok(),
            _ => None,
        };
        s.and_then(|s| self.p.string_id(s))
            .ok_or_else(|| self.link(linkage::NO_CLASS, format!("string #{index}")))
    }

    fn init(&self, at: InitAt, index: u16) -> Option<u32> {
        match at {
            InitAt::New => None,
            InitAt::InvokeStatic => {
                let m = self.static_method(index).ok()?;
                let decl = self.p.methods[m as usize].class;
                (!self.known_ready(decl)).then_some(decl)
            }
        }
    }
}

/// Whether vtable slot `s` has code.
pub fn has_code(s: Slot) -> bool {
    matches!(s, Slot::Method(_))
}
