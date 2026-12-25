//! Generates `guests/vita/nids/src/generated.rs` from the vita-headers NID
//! database (`db/360/*.yml`, overlaid by `db/363/*.yml`), which
//! `fetch.sh` downloads at the pinned commit. Run it only to regenerate;
//! normal builds use the committed output.
//!
//! ```text
//! relift-vita-nids-gen DB_DIR OUT_FILE
//! ```
//!
//! `DB_DIR` holds the downloaded `db` folder. The database is a regular
//! subset of YAML, read here line by line; a line outside that subset
//! stops the run.
//!
//! Kernel libraries of firmware 3.63 replace none of 3.60: their NIDs differ,
//! so both are kept. A name that has several NIDs maps to the lowest NID of
//! the oldest firmware that has it.

use std::collections::BTreeMap;
use std::fmt::Write as _;
use std::path::Path;
use std::process::ExitCode;

#[derive(Default)]
struct Library {
    name: String,
    kernel: bool,
    rank: u8,
    functions: BTreeMap<(u32, String), ()>,
    variables: BTreeMap<(u32, String), ()>,
}

enum Section {
    None,
    Functions,
    Variables,
}

fn parse_nid(text: &str) -> Result<u32, String> {
    let digits = text
        .strip_prefix("0x")
        .ok_or_else(|| format!("not a hex NID: {text}"))?;
    u32::from_str_radix(digits, 16).map_err(|e| format!("bad NID {text}: {e}"))
}

fn parse_file(path: &Path, rank: u8, libraries: &mut BTreeMap<u32, Library>) -> Result<(), String> {
    let text = std::fs::read_to_string(path).map_err(|e| format!("{}: {e}", path.display()))?;
    let mut current: Option<(u32, Library)> = None;
    let mut section = Section::None;
    let finish = |current: &mut Option<(u32, Library)>,
                  libraries: &mut BTreeMap<u32, Library>|
     -> Result<(), String> {
        if let Some((nid, lib)) = current.take() {
            match libraries.get_mut(&nid) {
                None => {
                    libraries.insert(nid, lib);
                }
                Some(have) => {
                    if have.name != lib.name || have.kernel != lib.kernel {
                        return Err(format!(
                            "library NID {nid:#010x} is both {} and {}",
                            have.name, lib.name
                        ));
                    }
                    have.functions.extend(lib.functions);
                    have.variables.extend(lib.variables);
                }
            }
        }
        Ok(())
    };
    for (n, raw) in text.lines().enumerate() {
        let at = |what: &str| format!("{}:{}: {what}: {raw:?}", path.display(), n + 1);
        let line = raw.trim_end();
        let trimmed = line.trim_start();
        if trimmed.is_empty() || trimmed.starts_with('#') {
            continue;
        }
        let indent = line.len() - trimmed.len();
        match indent {
            0 => {
                if !(trimmed.starts_with("version:")
                    || trimmed.starts_with("firmware:")
                    || trimmed == "modules:")
                {
                    return Err(at("unknown top-level line"));
                }
            }
            2 => {
                if !trimmed.ends_with(':') {
                    return Err(at("unknown module line"));
                }
            }
            4 => {
                if !(trimmed == "libraries:" || trimmed.starts_with("nid:")) {
                    return Err(at("unknown module field"));
                }
            }
            6 => {
                finish(&mut current, libraries)?;
                let lib = trimmed
                    .strip_suffix(':')
                    .ok_or_else(|| at("unknown library line"))?;
                section = Section::None;
                current = Some((
                    0,
                    Library {
                        name: lib.to_string(),
                        rank,
                        ..Library::default()
                    },
                ));
            }
            8 => {
                let (_, lib) = current
                    .as_mut()
                    .ok_or_else(|| at("field outside a library"))?;
                if let Some(v) = trimmed.strip_prefix("kernel:") {
                    lib.kernel = match v.trim() {
                        "true" => true,
                        "false" => false,
                        _ => return Err(at("bad kernel flag")),
                    };
                } else if let Some(v) = trimmed.strip_prefix("nid:") {
                    current.as_mut().ok_or_else(|| at("no library"))?.0 =
                        parse_nid(v.trim()).map_err(|e| at(&e))?;
                } else if trimmed == "functions:" {
                    section = Section::Functions;
                } else if trimmed == "variables:" {
                    section = Section::Variables;
                } else if !trimmed.starts_with("stubname:") {
                    return Err(at("unknown library field"));
                }
            }
            10 => {
                let (_, lib) = current
                    .as_mut()
                    .ok_or_else(|| at("entry outside a library"))?;
                let (sym, nid) = trimmed
                    .split_once(':')
                    .ok_or_else(|| at("entry without a colon"))?;
                if sym.is_empty() || !sym.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'_') {
                    return Err(at("bad symbol name"));
                }
                let nid = parse_nid(nid.trim()).map_err(|e| at(&e))?;
                let map = match section {
                    Section::Functions => &mut lib.functions,
                    Section::Variables => &mut lib.variables,
                    Section::None => return Err(at("entry outside functions and variables")),
                };
                map.insert((nid, sym.to_string()), ());
            }
            _ => return Err(at("unexpected indent")),
        }
    }
    finish(&mut current, libraries)?;
    Ok(())
}

fn render(libraries: &BTreeMap<u32, Library>) -> Result<String, String> {
    let mut names: BTreeMap<String, (u8, u32)> = BTreeMap::new();
    let mut out = String::new();
    out.push_str("//! The PS Vita NID tables, generated from the vita-headers NID database by\n");
    out.push_str("//! `guests/vita/nids/gen`; do not edit.\n\n");
    out.push_str("use crate::Library;\n\n");
    out.push_str("pub(crate) static LIBRARIES: &[Library] = &[\n");
    for (nid, lib) in libraries {
        write!(
            out,
            "Library {{ nid: {nid:#010x}, name: {:?}, kernel: {}, functions: &[",
            lib.name, lib.kernel
        )
        .map_err(|e| e.to_string())?;
        for ((fnid, sym), ()) in &lib.functions {
            write!(out, "({fnid:#010x}, {sym:?}),").map_err(|e| e.to_string())?;
            note(&mut names, sym, lib.rank, *fnid);
        }
        out.push_str("], variables: &[");
        for ((vnid, sym), ()) in &lib.variables {
            write!(out, "({vnid:#010x}, {sym:?}),").map_err(|e| e.to_string())?;
            note(&mut names, sym, lib.rank, *vnid);
        }
        out.push_str("] },\n");
    }
    out.push_str("];\n\npub(crate) static NAMES: &[(&str, u32)] = &[\n");
    for (sym, (_, nid)) in &names {
        writeln!(out, "({sym:?}, {nid:#010x}),").map_err(|e| e.to_string())?;
    }
    out.push_str("];\n");
    Ok(out)
}

fn note(names: &mut BTreeMap<String, (u8, u32)>, sym: &str, rank: u8, nid: u32) {
    let entry = names.entry(sym.to_string()).or_insert((rank, nid));
    if (rank, nid) < *entry {
        *entry = (rank, nid);
    }
}

fn run(db: &Path, out: &Path) -> Result<(), String> {
    let mut libraries = BTreeMap::new();
    for (rank, fw) in [(0u8, "360"), (1, "363")] {
        let dir = db.join(fw);
        let mut files: Vec<_> = std::fs::read_dir(&dir)
            .map_err(|e| format!("{}: {e}", dir.display()))?
            .filter_map(Result::ok)
            .map(|e| e.path())
            .filter(|p| p.extension().is_some_and(|x| x == "yml"))
            .collect();
        files.sort();
        for f in &files {
            parse_file(f, rank, &mut libraries)?;
        }
    }
    let text = render(&libraries)?;
    relift_cache::write_if_changed(out, text.as_bytes())
        .map(|_| ())
        .map_err(|e| format!("{}: {e}", out.display()))
}

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args().collect();
    if args.len() != 3 {
        eprintln!("usage: relift-vita-nids-gen DB_DIR OUT_FILE");
        return ExitCode::from(2);
    }
    match run(Path::new(&args[1]), Path::new(&args[2])) {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            eprintln!("{e}");
            ExitCode::FAILURE
        }
    }
}
