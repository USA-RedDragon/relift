//! The Java ME guest's build-time linker: a closed program (the MIDlet
//! suite's classes and the class library's) linked into the class table,
//! layouts, vtables, itables, statics and string table of
//! `runtime/cpus/jobj`, every method lifted to `relift-ir` by cpus/jvm
//! (a method that does not lift stops the build; there is no
//! interpreter), and emitted as C by `relift-emit`, with the program's
//! tables as C data ([`cgen`]) for `runtime/cpus/jvm`.

pub mod cgen;
pub mod frontend;
pub mod input;
pub mod lift;
pub mod link;
pub mod resolve;

use std::collections::BTreeMap;
use std::fmt;
use std::path::Path;

use relift_cpu_jvm::natives;
use relift_emit::{Function, Insn, Options, emit};
use relift_java_formats::class::ClassFile;

pub use link::Program;

/// The folder of the bootstrap class library's class files.
pub const LIBRARY_CLASSES: &str = concat!(env!("CARGO_MANIFEST_DIR"), "/library/classes");

/// Why a program does not build.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum BuildError {
    /// A class file does not parse.
    Class(String),
    /// The classes do not link.
    Link(String),
    /// A method does not lift.
    Lift {
        /// `pkg/Cls.name(desc)`.
        method: String,
        /// Why.
        message: String,
    },
    /// A native method has no implementation in runtime/cpus/jvm.
    Native(String),
}

impl fmt::Display for BuildError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            BuildError::Class(m) | BuildError::Link(m) => f.write_str(m),
            BuildError::Lift { method, message } => write!(f, "{method}: {message}"),
            BuildError::Native(m) => write!(f, "native method {m} has no implementation"),
        }
    }
}

impl std::error::Error for BuildError {}

/// What [`build`] makes.
#[derive(Debug)]
pub struct Built {
    /// The emitted C files and the program file `program.c`.
    pub files: Vec<relift_emit::File>,
    /// Methods with bytecode, every one lifted.
    pub lifted: usize,
    /// Native methods, each bound to runtime/cpus/jvm.
    pub natives: usize,
    /// Abstract methods.
    pub abstracts: usize,
    /// Bytecode instructions lifted.
    pub instructions: usize,
    /// Instructions the emitter reports as undefined at run time: always 0.
    pub undefined: usize,
}

/// Reads every `.class` file under `dir`.
///
/// # Errors
///
/// A file cannot be read or does not parse.
pub fn read_classes(dir: &Path) -> Result<Vec<ClassFile>, BuildError> {
    let mut out = Vec::new();
    let mut work = vec![dir.to_path_buf()];
    let mut paths = Vec::new();
    while let Some(d) = work.pop() {
        let rd = std::fs::read_dir(&d)
            .map_err(|e| BuildError::Class(format!("{}: {e}", d.display())))?;
        for ent in rd {
            let p = ent
                .map_err(|e| BuildError::Class(format!("{}: {e}", d.display())))?
                .path();
            if p.is_dir() {
                work.push(p);
            } else if p.extension().is_some_and(|x| x == "class") {
                paths.push(p);
            }
        }
    }
    paths.sort();
    for p in paths {
        let bytes =
            std::fs::read(&p).map_err(|e| BuildError::Class(format!("{}: {e}", p.display())))?;
        out.push(
            ClassFile::parse(&bytes)
                .map_err(|e| BuildError::Class(format!("{}: {e}", p.display())))?,
        );
    }
    Ok(out)
}

/// Links `classes` (the program's and the library's), lifts every method
/// and emits the C of a program whose entry is `main_class.main`.
///
/// # Errors
///
/// The classes do not link, a method does not lift, or a native method
/// has no implementation.
pub fn build(classes: Vec<ClassFile>, main_class: &str) -> Result<Built, BuildError> {
    let p = Program::link(classes)?;
    let main = p
        .id(main_class)
        .and_then(|c| p.find_method(c, "main", "([Ljava/lang/String;)V"))
        .filter(|m| p.methods[*m as usize].class == p.id(main_class).unwrap_or(u32::MAX))
        .ok_or_else(|| BuildError::Link(format!("{main_class} has no main(String[])")))?;
    let slots = u16::try_from(p.max_frame())
        .map_err(|_| BuildError::Link("a frame of more than 65535 slots".into()))?;
    let mut names = Vec::with_capacity(p.methods.len());
    let mut bodies = Vec::with_capacity(p.methods.len());
    let (mut natives, mut abstracts) = (0, 0);
    for (id, m) in p.methods.iter().enumerate() {
        let name = if m.access.has(link::Access::NATIVE) {
            natives += 1;
            let cls = &p.classes[m.class as usize].name;
            natives::symbol(cls, &m.name, &m.desc)
                .ok_or_else(|| BuildError::Native(format!("{cls}.{}{}", m.name, m.desc)))?
                .to_owned()
        } else {
            if m.access.has(link::Access::ABSTRACT) {
                abstracts += 1;
            }
            frontend::method_name(id as u32)
        };
        if m.access.has(link::Access::SYNCHRONIZED) && !m.access.has(link::Access::ABSTRACT) {
            bodies.push(Some(if m.access.has(link::Access::NATIVE) {
                name
            } else {
                frontend::body_name(id as u32)
            }));
            names.push(frontend::method_name(id as u32));
        } else {
            bodies.push(None);
            names.push(name);
        }
    }
    let mut lifted = Vec::new();
    for id in 0..p.methods.len() as u32 {
        if let Some(l) = lift::method(&p, id, slots)? {
            lifted.push(l);
        }
    }
    let fe = frontend::Java { slots, names };
    let fns: Vec<Function<'_>> = lifted
        .iter()
        .map(|l| {
            let mut tables = BTreeMap::new();
            for (pc, b) in &l.blocks {
                let t = lift::dynamic_targets(b);
                if !t.is_empty() {
                    tables.insert(*pc, t);
                }
            }
            let m = &p.methods[l.id as usize];
            Function {
                entry: link::method_addr(l.id),
                name: bodies[l.id as usize]
                    .clone()
                    .unwrap_or_else(|| fe.names[l.id as usize].clone()),
                guest_name: Some(format!(
                    "{}.{}{}",
                    p.classes[m.class as usize].name, m.name, m.desc
                )),
                span: l.span,
                insts: l
                    .blocks
                    .iter()
                    .map(|(pc, b)| (*pc, Insn::Lifted { block: b, raw: 0 }))
                    .collect(),
                tables,
                guesses: BTreeMap::new(),
                entries: BTreeMap::new(),
                pads: Default::default(),
            }
        })
        .collect();
    let out = emit(
        &fe,
        &fns,
        &[],
        &Options {
            unit_name: "rlj".into(),
            unit_symbol: "rlj_unit".into(),
            shard_bytes: 1 << 20,
            piece_bytes: 64 << 20,
            regs_in_context: true,
            ..Options::default()
        },
    );
    let mut files = out.files;
    files.push(relift_emit::File {
        name: "program.c".into(),
        text: cgen::program_c(&p, &fe, &bodies, main),
        fns: Vec::new(),
    });
    Ok(Built {
        files,
        lifted: lifted.len(),
        natives,
        abstracts,
        instructions: lifted.iter().map(|l| l.insns).sum(),
        undefined: out.undefined,
    })
}
