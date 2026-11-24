//! Generates the IA-32 lifting templates from the Sail x86 model
//! (`shina-lab/sail-x86`, MIT) through relift's overlay
//! `cpus/x86/gen/relift.sail`: one template per opcode of every map. Run it
//! only to regenerate; normal builds use the committed output.
//!
//! ```text
//! relift-cpu-x86-gen parse SAIL_LIB MODEL_DIR
//! relift-cpu-x86-gen try SAIL_LIB MODEL_DIR OPCODE...
//! relift-cpu-x86-gen gen SAIL_LIB MODEL_DIR
//! ```
//!
//! `SAIL_LIB` is the `lib` directory of the Sail compiler sources, as
//! `cpus/arm64/gen/fetch-sail.sh` downloads it; `MODEL_DIR` is the model's
//! `model` directory, read in the order of its `x86.sail_project`.
//! `OPCODE` is a hex opcode with its map's escape bytes: `01`, `0faf`,
//! `0f38f0`, `0f3a0f`.

mod cut;

use std::path::Path;
use std::process::ExitCode;

use relift_cpu_x86::decode::{Map, word};
use relift_sail::model::Model;
use relift_sail::stage::{self, Form};

use cut::{MAP, X86};

/// The overlay with relift's decode entry.
const OVERLAY: &str = include_str!("../relift.sail");

/// The legacy prefix bytes, which are no opcode of the base map.
const PREFIX_BYTES: [u8; 11] = [
    0x26, 0x2E, 0x36, 0x3E, 0x64, 0x65, 0x66, 0x67, 0xF0, 0xF2, 0xF3,
];

/// One template: an opcode of a map.
#[derive(Clone, Copy, Debug)]
struct Op {
    map: Map,
    code: u8,
}

impl Op {
    fn all() -> Vec<Op> {
        let mut out = Vec::new();
        for map in [Map::Base, Map::M0f, Map::M0f38, Map::M0f3a] {
            for code in 0..=255u8 {
                let skip = match map {
                    Map::Base => code == 0x0F || PREFIX_BYTES.contains(&code),
                    Map::M0f => code == 0x38 || code == 0x3A,
                    _ => false,
                };
                if !skip {
                    out.push(Op { map, code });
                }
            }
        }
        out
    }

    fn parse(s: &str) -> Option<Op> {
        let s = s.replace(' ', "").to_ascii_lowercase();
        let (map, rest) = if let Some(r) = s.strip_prefix("0f38") {
            (Map::M0f38, r)
        } else if let Some(r) = s.strip_prefix("0f3a") {
            (Map::M0f3a, r)
        } else if s.len() == 4
            && let Some(r) = s.strip_prefix("0f")
        {
            (Map::M0f, r)
        } else {
            (Map::Base, s.as_str())
        };
        let code = u8::from_str_radix(rest, 16).ok()?;
        Some(Op { map, code })
    }
}

impl Form for Op {
    fn name(&self) -> String {
        let m = match self.map {
            Map::Base => "Op",
            Map::M0f => "Op0f",
            Map::M0f38 => "Op0f38",
            Map::M0f3a => "Op0f3a",
        };
        format!("{m}{:02X}", self.code)
    }

    fn mask(&self) -> u32 {
        word::MAP | word::OPCODE
    }

    fn value(&self) -> u32 {
        ((self.map as u32) << word::MAP_SHIFT) | u32::from(self.code)
    }

    fn group(&self) -> Option<&'static str> {
        Some("__X86Decode")
    }

    fn reachable(&self, _known: u32, _value: u32) -> bool {
        true
    }
}

/// The model's files in the order of `x86.sail_project`.
fn files(dir: &Path) -> Result<Vec<String>, String> {
    let p = dir.join("x86.sail_project");
    let text = std::fs::read_to_string(&p).map_err(|e| format!("{}: {e}", p.display()))?;
    Ok(text
        .lines()
        .map(|l| l.trim().trim_end_matches(','))
        .filter(|l| l.ends_with(".sail"))
        .map(str::to_string)
        .collect())
}

fn load(lib: &str, dir: &str) -> Result<Model, String> {
    let dir = Path::new(dir);
    let files = files(dir)?;
    let refs: Vec<&str> = files.iter().map(String::as_str).collect();
    let mut m =
        Model::load(Path::new(lib), dir, &refs).map_err(|e| format!("{}: {e}", dir.display()))?;
    m.overlay_text(OVERLAY);
    Ok(m)
}

fn one(m: &Model, o: &Op) -> Result<stage::Template, String> {
    MAP.with(|c| c.set(o.map));
    stage::template::<X86>(m, o)
}

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args().collect();
    let usage = || {
        eprintln!(
            "usage: relift-cpu-x86-gen parse|gen SAIL_LIB MODEL_DIR | try SAIL_LIB MODEL_DIR OPCODE..."
        );
        ExitCode::from(2)
    };
    if args.len() < 4 {
        return usage();
    }
    let m = match load(&args[2], &args[3]) {
        Ok(m) => m,
        Err(e) => {
            eprintln!("{e}");
            return ExitCode::FAILURE;
        }
    };
    match args[1].as_str() {
        "parse" => {
            let (ok, bad) = m.parse_all();
            for (n, e) in &bad {
                println!("{n}: {e}");
            }
            eprintln!("{ok} functions parsed, {} failed", bad.len());
            ExitCode::SUCCESS
        }
        "try" => {
            relift_sail::eval::set_trace(true);
            for a in &args[4..] {
                let Some(o) = Op::parse(a) else {
                    println!("{a}: not an opcode");
                    continue;
                };
                match one(&m, &o) {
                    Ok(t) => println!("{}", t.code),
                    Err(e) => println!("{}: {e}", o.name()),
                }
            }
            ExitCode::SUCCESS
        }
        "survey" => {
            let mut ok = 0;
            let ops = Op::all();
            for o in &ops {
                match one(&m, o) {
                    Ok(_) => ok += 1,
                    Err(e) => println!("{}: {}", o.name(), e.chars().take(160).collect::<String>()),
                }
            }
            eprintln!("{ok} of {} templates generated", ops.len());
            ExitCode::SUCCESS
        }
        _ => usage(),
    }
}
