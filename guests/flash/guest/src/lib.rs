//! The Flash guest's AVM2 build: every ABC file of a movie, of its
//! sprites and of the SWFs its `DefineBinaryData` characters embed, each
//! method body verified and lifted by `relift-cpu-avm2` and emitted as C
//! through `relift-emit`, one C function per body.
//!
//! An ABC file is known by the SHA-256 of its exact bytes, the bytes
//! Ruffle gives `AotMethodSource::methods_for_abc`: a `DoAbc` tag's data,
//! or a `DoAbc2` tag's data after its flags and name. Its C lives in its
//! own directory, `abc_<hash>/`, with a method table (`table.c`,
//! [`table_symbol`]) that maps each method index with a body to its C
//! function. A method that does not verify or lift gets a stop entry
//! instead: a C function that reports the ABC's hash, the method index and
//! why ([`Stop`]), never an interpreter.
//!
//! The C includes the ABI header `rl_avm2.h` ([`HEADER`], committed as
//! `runtime/guests/flash/include/rl_avm2.h`).

use std::collections::{BTreeMap, BTreeSet};
use std::fmt::Write as _;

use relift_cpu_avm2::frontend::{Avm2, dynamic_targets, prepare};
use relift_cpu_avm2::{Module, lift_body, verify};
use relift_emit::{File, Function, Insn, Options, emit};
use relift_ir::Block;
use sha2::{Digest as _, Sha256};

/// The ABI header the C includes, as `rl_avm2.h`.
pub fn header() -> String {
    relift_cpu_avm2::frontend::header()
}

/// The header's file name.
pub const HEADER: &str = relift_cpu_avm2::frontend::HEADER_NAME;

/// Why a movie or an ABC file was refused.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Error {
    /// What is wrong.
    pub message: String,
}

impl core::fmt::Display for Error {
    fn fmt(&self, f: &mut core::fmt::Formatter<'_>) -> core::fmt::Result {
        f.write_str(&self.message)
    }
}

impl std::error::Error for Error {}

/// Where an ABC file was found: the chain of binary-data character ids
/// from the root movie (empty for the root), the sprite and the frame.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Origin {
    /// The `DefineBinaryData` ids leading to the movie that holds it.
    pub embedded: Vec<u16>,
    /// The `DoAbc2` name, empty for `DoAbc`.
    pub name: String,
    /// The sprite whose timeline holds it, `None` for the main timeline.
    pub sprite: Option<u16>,
    /// The frame.
    pub frame: u16,
}

/// One embedded SWF [`build`] found, and what came of it.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Embedded {
    /// The ids from the root movie to it, its own last.
    pub path: Vec<u16>,
    /// How many ABC files it holds, or why it did not parse or was not
    /// followed.
    pub result: Result<usize, String>,
}

/// A method that has a stop entry in place of lifted code.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Stop {
    /// The index in the ABC file's method list.
    pub method: u32,
    /// The body index.
    pub body: usize,
    /// Why it was not lifted.
    pub reason: String,
}

/// The lifted C of one ABC file.
#[derive(Debug)]
pub struct Abc {
    /// SHA-256 of the ABC bytes.
    pub sha256: [u8; 32],
    /// Where it was found (the first place, when one file occurs twice).
    pub origins: Vec<Origin>,
    /// Its files: the emitted shards, the prelude and unit table, and
    /// `table.c`, relative to `abc_<hash>/`.
    pub files: Vec<File>,
    /// Method bodies.
    pub bodies: usize,
    /// Bodies lifted to C.
    pub lifted: usize,
    /// Instructions lifted.
    pub instructions: usize,
    /// The methods with stop entries.
    pub stops: Vec<Stop>,
    /// Blocks the emitter reports as undefined at run time.
    pub undefined: usize,
}

impl Abc {
    /// The directory of its files.
    pub fn dir(&self) -> String {
        format!("abc_{}", prefix(&self.sha256))
    }
}

/// What [`build`] makes of a movie.
#[derive(Debug, Default)]
pub struct Build {
    /// Every distinct ABC file, in the order found.
    pub abcs: Vec<Abc>,
    /// Every embedded SWF found.
    pub embedded: Vec<Embedded>,
}

impl Build {
    /// A plain-text report: each ABC file, its counts and stops, and each
    /// embedded SWF.
    pub fn report(&self) -> String {
        let mut t = String::new();
        for a in &self.abcs {
            let _ = writeln!(
                t,
                "abc {} bodies {} lifted {} instructions {} stops {} undefined {}",
                hex(&a.sha256),
                a.bodies,
                a.lifted,
                a.instructions,
                a.stops.len(),
                a.undefined
            );
            for o in &a.origins {
                let _ = writeln!(
                    t,
                    "  at embedded {:?} name {:?} sprite {:?} frame {}",
                    o.embedded, o.name, o.sprite, o.frame
                );
            }
            for s in &a.stops {
                let _ = writeln!(
                    t,
                    "  stop method {} body {}: {}",
                    s.method, s.body, s.reason
                );
            }
        }
        for e in &self.embedded {
            let _ = match &e.result {
                Ok(n) => writeln!(t, "embedded {:?}: {n} abc", e.path),
                Err(m) => writeln!(t, "embedded {:?}: {m}", e.path),
            };
        }
        t
    }
}

fn hex(b: &[u8]) -> String {
    b.iter().fold(String::new(), |mut s, x| {
        let _ = write!(s, "{x:02x}");
        s
    })
}

/// The hexadecimal ABC hash used for its directory and C symbols.
pub fn prefix(sha256: &[u8; 32]) -> String {
    hex(sha256)
}

/// The C function of method `method` of the ABC file with hash `sha256`.
pub fn method_symbol(sha256: &[u8; 32], method: u32) -> String {
    format!("rl_avm2_{}_m{method}", prefix(sha256))
}

/// The stop entry of method `method`.
pub fn stop_symbol(sha256: &[u8; 32], method: u32) -> String {
    format!("rl_avm2_{}_stop{method}", prefix(sha256))
}

/// The method table (`const rl_avm2_table`) of the ABC file.
pub fn table_symbol(sha256: &[u8; 32]) -> String {
    format!("rl_avm2_{}_table", prefix(sha256))
}

/// The SHA-256 of `data`.
pub fn sha256(data: &[u8]) -> [u8; 32] {
    Sha256::digest(data).into()
}

/// Lifts every ABC file of the movie `swf` and of the SWFs it embeds.
///
/// # Errors
///
/// The root movie or an ABC file does not parse. An embedded SWF that
/// does not parse is reported in [`Build::embedded`] instead.
pub fn build(swf: &[u8]) -> Result<Build, Error> {
    let movie = relift_flash_formats::parse(swf).map_err(|e| Error {
        message: e.to_string(),
    })?;
    let mut out = Build::default();
    let mut seen: BTreeMap<[u8; 32], usize> = BTreeMap::new();
    add_abcs(&movie, &[], &mut out, &mut seen)?;
    let mut pending = Vec::new();
    queue_embedded(movie, &[], &mut pending);
    while let Some((path, bytes)) = pending.pop() {
        match relift_flash_formats::parse(&bytes) {
            Ok(movie) => {
                add_abcs(&movie, &path, &mut out, &mut seen)?;
                out.embedded.push(Embedded {
                    path: path.clone(),
                    result: Ok(movie.abc.len()),
                });
                queue_embedded(movie, &path, &mut pending);
            }
            Err(e) => out.embedded.push(Embedded {
                path,
                result: Err(e.to_string()),
            }),
        }
    }
    Ok(out)
}

fn add_abcs(
    movie: &relift_flash_formats::Movie,
    path: &[u16],
    out: &mut Build,
    seen: &mut BTreeMap<[u8; 32], usize>,
) -> Result<(), Error> {
    for unit in &movie.abc {
        let origin = Origin {
            embedded: path.to_vec(),
            name: unit.name.clone(),
            sprite: unit.sprite,
            frame: unit.frame,
        };
        let hash = sha256(&unit.data);
        if let Some(&i) = seen.get(&hash) {
            out.abcs[i].origins.push(origin);
            continue;
        }
        let mut abc = lift_abc(&unit.data)?;
        abc.origins.push(origin);
        seen.insert(hash, out.abcs.len());
        out.abcs.push(abc);
    }
    Ok(())
}

fn queue_embedded(
    movie: relift_flash_formats::Movie,
    path: &[u16],
    pending: &mut Vec<(Vec<u16>, Vec<u8>)>,
) {
    for bin in movie.binary.into_iter().rev() {
        if bin.embedded_swf().is_some() {
            let mut sub = path.to_vec();
            sub.push(bin.id);
            pending.push((sub, bin.data));
        }
    }
}

/// One body ready for the emit.
struct Body {
    method: u32,
    slots: u32,
    entry: u64,
    span: u64,
    blocks: BTreeMap<u64, Block>,
}

/// Lifts the ABC file `data` on its own.
///
/// # Errors
///
/// The bytes are not an ABC file.
pub fn lift_abc(data: &[u8]) -> Result<Abc, Error> {
    let hash = sha256(data);
    let module = Module::read(data).map_err(|e| Error {
        message: format!("abc {}: {e}", hex(&hash)),
    })?;
    let mut stops = Vec::new();
    let mut ready = Vec::new();
    let mut next_base = 0u64;
    let mut instructions = 0;
    let mut widest = 1;
    let mut claimed = BTreeSet::new();
    for (bi, body) in module.bodies().iter().enumerate() {
        let method = body.method.0;
        let mut stop = |reason: String| {
            stops.push(Stop {
                method,
                body: bi,
                reason,
            })
        };
        if !claimed.insert(method) {
            return Err(Error {
                message: format!("abc {}: a second body for method {method}", hex(&hash)),
            });
        }
        let base = next_base;
        let span = (body.code.len() as u64).max(1);
        next_base = base
            .checked_add(span)
            .filter(|end| *end <= 1 << 48)
            .ok_or_else(|| Error {
                message: format!(
                    "abc {}: method addresses overlap AVM2 site bits",
                    hex(&hash)
                ),
            })?;
        let v = match verify(&module, bi) {
            Ok(v) => v,
            Err(e) => {
                stop(format!("verify: {e}"));
                continue;
            }
        };
        let slots = u64::from(v.num_locals) + u64::from(v.max_stack) + u64::from(v.scope_limit);
        if slots > u64::from(relift_cpu_avm2::lift::regs::MAX_SLOTS) {
            stop("a register window this large".into());
            continue;
        }
        let slots = slots as u32;
        match lift_body(&module, bi, &v, base) {
            Ok(blocks) => {
                widest = widest.max(slots);
                ready.push((
                    bi,
                    v.instructions.len(),
                    Body {
                        method,
                        slots,
                        entry: base,
                        span,
                        blocks,
                    },
                ));
            }
            Err((at, e)) => stop(match at {
                Some(i) => format!("lift: instruction {i}: {e}"),
                None => format!("lift: exception dispatch: {e}"),
            }),
        }
    }
    let mut bodies = Vec::new();
    for (bi, count, body) in ready {
        match prepare(body.blocks, body.slots, widest, body.entry) {
            Ok(blocks) => {
                instructions += count;
                bodies.push(Body { blocks, ..body });
            }
            Err(e) => stops.push(Stop {
                method: body.method,
                body: bi,
                reason: format!("prepare: {e}"),
            }),
        }
    }
    let fe = Avm2::new(widest);
    let fns: Vec<Function<'_>> = bodies
        .iter()
        .map(|b| Function {
            entry: b.entry,
            name: method_symbol(&hash, b.method),
            guest_name: Some(format!("method {}", b.method)),
            span: b.span.max(1),
            insts: b
                .blocks
                .iter()
                .map(|(pc, block)| (*pc, Insn::Lifted { block, raw: 0 }))
                .collect(),
            tables: b
                .blocks
                .iter()
                .filter_map(|(pc, block)| {
                    let t = dynamic_targets(block);
                    (!t.is_empty()).then_some((*pc, t))
                })
                .collect(),
            guesses: BTreeMap::new(),
            entries: BTreeMap::new(),
            pads: Default::default(),
        })
        .collect();
    let out = emit(
        &fe,
        &fns,
        &[],
        &Options {
            unit_name: format!("abc_{}", prefix(&hash)),
            unit_symbol: format!("rl_avm2_{}_unit", prefix(&hash)),
            shard_bytes: 1 << 20,
            piece_bytes: 256 << 10,
            regs_in_context: true,
            image_id: hash,
            ..Options::default()
        },
    );
    stops.sort_by_key(|s| (s.method, s.body));
    let lifted = bodies.len();
    let mut files = out.files;
    files.push(File {
        name: "table.c".into(),
        text: table_c(&hash, &bodies, &stops),
        fns: Vec::new(),
    });
    Ok(Abc {
        sha256: hash,
        origins: Vec::new(),
        files,
        bodies: module.bodies().len(),
        lifted,
        instructions,
        stops,
        undefined: out.undefined,
    })
}

fn table_c(hash: &[u8; 32], bodies: &[Body], stops: &[Stop]) -> String {
    let mut t = format!("#include <{HEADER}>\n\n");
    let mut rows: BTreeMap<u32, (String, u32, bool)> = BTreeMap::new();
    for b in bodies {
        let name = method_symbol(hash, b.method);
        let _ = writeln!(t, "RL_LIFTED({name});");
        rows.insert(b.method, (name, b.slots, false));
    }
    let sha: Vec<String> = hash.iter().map(|b| format!("0x{b:02x}")).collect();
    if !stops.is_empty() {
        let _ = writeln!(
            t,
            "\nstatic const uint8_t abc_sha256[32] = {{{}}};\n",
            sha.join(", ")
        );
    }
    for s in stops {
        let name = stop_symbol(hash, s.method);
        let _ = writeln!(
            t,
            "static RL_LIFTED({name})\n{{\n    (void)mem;\n    return rl_avm2_stop(c, abc_sha256, {}u, {});\n}}\n",
            s.method,
            relift_guest::c_string(&s.reason)
        );
        rows.insert(s.method, (name, 0, true));
    }
    let sym = table_symbol(hash);
    let _ = writeln!(
        t,
        "static const rl_avm2_method methods[{}] = {{",
        rows.len().max(1)
    );
    for (method, (name, slots, stop)) in &rows {
        let _ = writeln!(
            t,
            "    {{{method}u, {slots}u, {}u, {name}}},",
            u32::from(*stop)
        );
    }
    if rows.is_empty() {
        t.push_str("    {0u, 0u, 1u, 0},\n");
    }
    t.push_str("};\n\n");
    let _ = writeln!(
        t,
        "const rl_avm2_table {sym} = {{\n    {{{}}},\n    {}u,\n    methods,\n}};",
        sha.join(", "),
        rows.len()
    );
    t
}
