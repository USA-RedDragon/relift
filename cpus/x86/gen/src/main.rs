//! Generates the IA-32 lifting templates from the Sail x86 model
//! (`shina-lab/sail-x86`). Run it only to regenerate; normal builds use the
//! committed output.
//!
//! ```text
//! relift-cpu-x86-gen parse SAIL_LIB MODEL_DIR
//! ```
//!
//! `SAIL_LIB` is the `lib` directory of the Sail compiler sources, as
//! `cpus/arm64/gen/fetch-sail.sh` downloads it; `MODEL_DIR` is the model's
//! `model` directory, read in the order of its `x86.sail_project`.

use std::path::Path;
use std::process::ExitCode;

use relift_sail::model::Model;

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
    Model::load(Path::new(lib), dir, &refs).map_err(|e| format!("{}: {e}", dir.display()))
}

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args().collect();
    if args.len() < 4 {
        eprintln!("usage: relift-cpu-x86-gen parse SAIL_LIB MODEL_DIR");
        return ExitCode::from(2);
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
        _ => ExitCode::from(2),
    }
}
