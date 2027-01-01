//! The Android guest's whole-DEX build: a closed program (the app's DEX
//! classes and the class library's) linked by `relift-jlink` into the
//! class table, layouts, vtables, itables, statics and string table of
//! `runtime/cpus/jobj`, every method lifted to `relift-ir` by cpus/dalvik
//! (a method that does not lift stops the build, naming it as
//! `Lpkg/Cls;->name(desc)`; there is no interpreter), and emitted as C by
//! `relift-emit`, with the program's tables as C data ([`cgen`]) for the
//! runtime's Java layer `runtime/cpus/jvm`, whose frame ABI it shares.

pub mod cgen;
pub mod frontend;
pub mod input;
pub mod lift;
pub mod link;
pub mod resolve;

use std::collections::BTreeMap;
use std::fmt;
use std::path::Path;

use relift_android_formats::dex::DexFile;
use relift_cpu_jvm::natives;
use relift_emit::{Function, Insn, Options, emit};

pub use link::Program;

/// Why a program does not build.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum BuildError {
    /// A DEX file does not parse.
    Dex(String),
    /// The classes do not link.
    Link(String),
    /// A method does not lift.
    Lift {
        /// `Lpkg/Cls;->name(desc)`.
        method: String,
        /// Why.
        message: String,
    },
    /// A native method has no implementation in the runtime.
    Native(String),
    /// Code the build cannot lift by its nature (dynamic code loading):
    /// a `stop report` line naming the caller.
    Stop(String),
}

impl fmt::Display for BuildError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            BuildError::Dex(m) | BuildError::Link(m) | BuildError::Stop(m) => f.write_str(m),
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
    /// Methods with code, every one lifted.
    pub lifted: usize,
    /// Native methods, each bound to the runtime.
    pub natives: usize,
    /// Abstract methods.
    pub abstracts: usize,
    /// Dalvik instructions lifted.
    pub instructions: usize,
    /// Instructions the emitter reports as undefined at run time: always 0.
    pub undefined: usize,
}

/// Reads and parses a DEX file.
///
/// # Errors
///
/// The file cannot be read or does not parse.
pub fn read_dex(path: &Path) -> Result<DexFile, BuildError> {
    let bytes =
        std::fs::read(path).map_err(|e| BuildError::Dex(format!("{}: {e}", path.display())))?;
    DexFile::parse(&bytes).map_err(|e| BuildError::Dex(format!("{}: {e}", path.display())))
}

fn arg_words(desc: &str) -> u32 {
    let mut n = 0;
    let mut s = desc.trim_start_matches('(').chars().peekable();
    while let Some(c) = s.next() {
        match c {
            ')' => break,
            'J' | 'D' => n += 2,
            'L' => {
                for c in s.by_ref() {
                    if c == ';' {
                        break;
                    }
                }
                n += 1;
            }
            '[' => {
                while s.peek() == Some(&'[') {
                    s.next();
                }
                if s.next() == Some('L') {
                    for c in s.by_ref() {
                        if c == ';' {
                            break;
                        }
                    }
                }
                n += 1;
            }
            _ => n += 1,
        }
    }
    n
}

/// Links `files` (the program's and the library's DEX), lifts every
/// method and emits the C of a program whose entry is
/// `main_class.main(String[])` (`main_class` as `pkg/Cls`).
///
/// # Errors
///
/// The classes do not link, a method does not lift, a native method has
/// no implementation, or the code loads code at run time.
pub fn build(files: Vec<DexFile>, main_class: &str) -> Result<Built, BuildError> {
    let p = Program::link(files)?;
    let main = p
        .id(main_class)
        .and_then(|class| {
            p.find_method(class, "main", "([Ljava/lang/String;)V")
                .filter(|&id| {
                    let method = &p.methods[id as usize];
                    method.class == class && method.access.has(link::Access::STATIC)
                })
        })
        .ok_or_else(|| BuildError::Link(format!("{main_class} has no static main(String[])")))?;
    let words = p
        .methods
        .iter()
        .map(|m| arg_words(&m.desc) + u32::from(!m.access.has(link::Access::STATIC)))
        .max()
        .unwrap_or(0);
    let slots = u16::try_from(p.max_frame().max(words).max(1))
        .map_err(|_| BuildError::Link("a frame of more than 65535 registers".into()))?;
    let mut names = Vec::with_capacity(p.methods.len());
    let (mut natives, mut abstracts) = (0, 0);
    for (id, m) in p.methods.iter().enumerate() {
        let name = if m.access.has(link::Access::NATIVE) {
            natives += 1;
            natives::symbol(&p.classes[m.class as usize].name, &m.name, &m.desc)
                .ok_or_else(|| BuildError::Native(p.method_name(id as u32)))?
                .to_string()
        } else {
            if m.access.has(link::Access::ABSTRACT) {
                abstracts += 1;
            }
            frontend::method_name(id as u32)
        };
        names.push(name);
    }
    let mut data = lift::Data::default();
    let mut lifted = Vec::new();
    for id in 0..p.methods.len() as u32 {
        if let Some(l) = lift::method(&p, id, slots, &mut data)? {
            lifted.push(l);
        }
    }
    let fe = frontend::Android {
        slots,
        names,
        payloads: data.payloads,
    };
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
            Function {
                entry: l.entry,
                name: fe.names[l.id as usize].clone(),
                guest_name: Some(p.method_name(l.id)),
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
            unit_name: "rld".into(),
            unit_symbol: "rld_unit".into(),
            shard_bytes: 1 << 20,
            piece_bytes: 64 << 20,
            regs_in_context: true,
            ..Options::default()
        },
    );
    let ids: Vec<u32> = lifted.iter().map(|l| l.id).collect();
    let mut files = out.files;
    files.push(relift_emit::File {
        name: "program.c".into(),
        text: cgen::program_c(&p, &fe, main, &ids),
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

#[test]
fn wide_arguments_take_two_words_but_arrays_take_one() {
    assert_eq!(arg_words("(JD[J[[D[Ljava/lang/Double;)J"), 7);
    assert_eq!(arg_words("()D"), 0);
}
