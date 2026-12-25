//! Test support for the JVM frontend's oracles, shared by the semantics
//! test of `relift-cpu-jvm` and the javap test of `relift-cpu-jvm-gen`:
//! the fixture classes (`cpus/jvm/tests/fixtures/classes.tsv`, written by
//! `tests/fixtures/build.sh`) and a fake resolver over them. Classes,
//! fields and methods get ids, offsets and addresses in the order they
//! first appear, as a guest's build would assign them. Used only by tests.

use std::collections::HashMap;

use relift_cpu_jvm::{
    Const, InitAt, Invoke, Link, Pool, Resolver, Sig, StaticField, Target, Type, linkage,
};

/// One method of a fixture class.
#[derive(Clone, Debug)]
pub struct Method {
    pub file: String,
    pub name: String,
    pub desc: String,
    pub access: u16,
    pub max_stack: u16,
    pub max_locals: u16,
    pub code: Vec<u8>,
    pub handlers: Vec<u32>,
}

/// A constant-pool entry the tests use.
#[derive(Clone, Debug)]
pub enum Entry {
    Int(i32),
    Float(u32),
    Long(i64),
    Double(u64),
    String,
    Class(String),
    Field(String, String, String),
    Method(String, String, String, bool),
}

/// Every fixture class.
pub struct Classes {
    pub methods: Vec<Method>,
    pub pools: HashMap<String, HashMap<u16, Entry>>,
}

/// The fixtures folder, `cpus/jvm/tests/fixtures`.
pub fn root() -> String {
    format!("{}/../tests/fixtures", env!("CARGO_MANIFEST_DIR"))
}

pub fn classes() -> Classes {
    let text = std::fs::read_to_string(format!("{}/classes.tsv", root())).unwrap();
    let mut methods = Vec::new();
    let mut pools: HashMap<String, HashMap<u16, Entry>> = HashMap::new();
    for l in text.lines() {
        let f: Vec<&str> = l.split('\t').collect();
        match f[0] {
            "M" => methods.push(Method {
                file: f[1].into(),
                name: f[2].into(),
                desc: f[3].into(),
                access: f[4].parse().unwrap(),
                max_stack: f[5].parse().unwrap(),
                max_locals: f[6].parse().unwrap(),
                code: (0..f[7].len() / 2)
                    .map(|i| u8::from_str_radix(&f[7][2 * i..2 * i + 2], 16).unwrap())
                    .collect(),
                handlers: if f[8] == "-" {
                    Vec::new()
                } else {
                    f[8].split(',').map(|h| h.parse().unwrap()).collect()
                },
            }),
            "P" => {
                let i: u16 = f[2].parse().unwrap();
                let e = match f[3] {
                    "I" => Entry::Int(f[4].parse().unwrap()),
                    "F" => Entry::Float(u32::from_str_radix(f[4], 16).unwrap()),
                    "J" => Entry::Long(f[4].parse().unwrap()),
                    "D" => Entry::Double(u64::from_str_radix(f[4], 16).unwrap()),
                    "S" => Entry::String,
                    "C" => Entry::Class(f[4].into()),
                    "f" => Entry::Field(f[4].into(), f[5].into(), f[6].into()),
                    k => Entry::Method(f[4].into(), f[5].into(), f[6].into(), k == "i"),
                };
                pools.entry(f[1].into()).or_default().insert(i, e);
            }
            _ => panic!("bad row {l}"),
        }
    }
    Classes { methods, pools }
}

/// A linkage error of `kind` named by the pool index.
fn miss(kind: u32, i: u16) -> Link {
    Link {
        kind,
        name: u32::from(i),
    }
}

/// The address of method number `i` of [`Classes::methods`].
pub fn method_addr(i: usize) -> u64 {
    0x10_0000 * (i as u64 + 1)
}

/// The address `java/lang/Object.<init>` and any other library method
/// resolves to: it returns at once.
pub const LIBRARY: u64 = 0xF000_0000;

/// The start of the static fields.
pub const STATICS: u64 = 0x1000;

/// A resolver over the pool of one class file, with ids shared by every
/// class file of the same version directory.
pub struct Fake<'a> {
    pub classes: &'a Classes,
    pub file: String,
    pub ids: &'a Ids,
    pub init: bool,
}

/// The ids one build assigns: class names, instance fields and static
/// fields, in the order they are first asked for.
#[derive(Default)]
pub struct Ids {
    pub names: std::cell::RefCell<Vec<String>>,
    pub fields: std::cell::RefCell<Vec<(String, String)>>,
    pub statics: std::cell::RefCell<Vec<(String, String)>>,
}

impl Ids {
    /// The name of class id `id`.
    pub fn class_name(&self, id: u32) -> String {
        self.names.borrow()[id as usize - 1].clone()
    }
}

impl<'a> Fake<'a> {
    pub fn new(classes: &'a Classes, ids: &'a Ids, file: &str) -> Fake<'a> {
        Fake {
            classes,
            file: file.into(),
            ids,
            init: true,
        }
    }

    fn entry(&self, i: u16) -> Option<&Entry> {
        self.classes.pools.get(&self.file)?.get(&i)
    }

    fn dir(&self) -> &str {
        self.file.split('/').next().unwrap_or("")
    }

    /// The id of the class named `n`.
    pub fn class_id(&self, n: &str) -> u32 {
        let mut v = self.ids.names.borrow_mut();
        match v.iter().position(|x| x == n) {
            Some(i) => i as u32 + 1,
            None => {
                v.push(n.to_string());
                v.len() as u32
            }
        }
    }

    fn slot(list: &std::cell::RefCell<Vec<(String, String)>>, k: (String, String)) -> u32 {
        let mut v = list.borrow_mut();
        match v.iter().position(|x| *x == k) {
            Some(i) => i as u32,
            None => {
                v.push(k);
                v.len() as u32 - 1
            }
        }
    }

    /// The index in [`Classes::methods`] of `owner.name desc` in this
    /// version directory.
    pub fn find(&self, owner: &str, name: &str, desc: &str) -> Option<usize> {
        let file = format!("{}/{owner}", self.dir());
        self.classes
            .methods
            .iter()
            .position(|m| m.file == file && m.name == name && m.desc == desc)
    }
}

impl Pool for Fake<'_> {
    fn constant(&self, i: u16) -> Option<Const> {
        Some(match self.entry(i)? {
            Entry::Int(x) => Const::Int(*x),
            Entry::Float(x) => Const::Float(*x),
            Entry::Long(x) => Const::Long(*x),
            Entry::Double(x) => Const::Double(*x),
            Entry::String => Const::String,
            Entry::Class(_) => Const::Class,
            _ => return None,
        })
    }

    fn field_type(&self, i: u16) -> Option<Type> {
        match self.entry(i)? {
            Entry::Field(_, _, d) => Type::parse(d),
            _ => None,
        }
    }

    fn method_sig(&self, i: u16) -> Option<Sig> {
        match self.entry(i)? {
            Entry::Method(_, _, d, _) => Sig::parse(d),
            _ => None,
        }
    }
}

impl Resolver for Fake<'_> {
    fn class(&self, i: u16) -> Result<u32, Link> {
        match self.entry(i) {
            Some(Entry::Class(n)) => Ok(self.class_id(n)),
            _ => Err(miss(linkage::NO_CLASS, i)),
        }
    }

    fn array_class(&self, i: u16) -> Result<u32, Link> {
        match self.entry(i) {
            Some(Entry::Class(n)) if n.starts_with('[') => Ok(self.class_id(&format!("[{n}"))),
            Some(Entry::Class(n)) => Ok(self.class_id(&format!("[L{n};"))),
            _ => Err(miss(linkage::NO_CLASS, i)),
        }
    }

    fn primitive_array(&self, t: u8) -> Result<u32, Link> {
        let n = match t {
            4 => "[Z",
            5 => "[C",
            6 => "[F",
            7 => "[D",
            8 => "[B",
            9 => "[S",
            10 => "[I",
            11 => "[J",
            _ => return Err(miss(linkage::NO_CLASS, u16::from(t))),
        };
        Ok(self.class_id(n))
    }

    fn instance_field(&self, i: u16) -> Result<u32, Link> {
        match self.entry(i) {
            Some(Entry::Field(o, n, _)) => {
                Ok(8 + 8 * Fake::slot(&self.ids.fields, (o.clone(), n.clone())))
            }
            _ => Err(miss(linkage::NO_FIELD, i)),
        }
    }

    fn static_field(&self, i: u16) -> Result<StaticField, Link> {
        match self.entry(i) {
            Some(Entry::Field(o, n, _)) => Ok(StaticField {
                addr: STATICS
                    + 8 * u64::from(Fake::slot(&self.ids.statics, (o.clone(), n.clone()))),
                init: self.init.then(|| self.class_id(o)),
            }),
            _ => Err(miss(linkage::NO_FIELD, i)),
        }
    }

    fn method(&self, kind: Invoke, i: u16) -> Result<Target, Link> {
        let Some(Entry::Method(o, n, d, iface)) = self.entry(i) else {
            return Err(miss(linkage::NO_METHOD, i));
        };
        let Some(m) = self.find(o, n, d) else {
            return Ok(Target::Direct(LIBRARY));
        };
        Ok(match kind {
            Invoke::Virtual if self.classes.methods[m].access & 0x12 == 0 => {
                Target::Virtual(m as u32)
            }
            Invoke::Interface | Invoke::Virtual if *iface => Target::Interface {
                iface: self.class_id(o),
                slot: m as u32,
            },
            _ => Target::Direct(method_addr(m)),
        })
    }

    fn string(&self, i: u16) -> Result<u32, Link> {
        match self.entry(i) {
            Some(Entry::String) => Ok(u32::from(i)),
            _ => Err(miss(linkage::NO_CLASS, i)),
        }
    }

    fn init(&self, _at: InitAt, i: u16) -> Option<u32> {
        if !self.init {
            return None;
        }
        match self.entry(i)? {
            Entry::Class(n) => Some(self.class_id(n)),
            Entry::Method(o, ..) => Some(self.class_id(o)),
            _ => None,
        }
    }
}
