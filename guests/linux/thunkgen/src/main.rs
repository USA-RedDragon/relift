//! `relift-thunkgen`: writes a library's thunk sources from its headers and
//! annotation file, or with `--check` fails when the committed sources
//! differ.

use std::path::PathBuf;
use std::process::ExitCode;

use clap::Parser;
use relift_linux_thunkgen::config::Config;
use relift_linux_thunkgen::{Env, generate};

/// Generate the thunks that let lifted i386 Linux programs call a host library.
#[derive(Parser, Debug)]
#[command(name = "relift-thunkgen", version)]
struct Cli {
    /// The library's annotation file (`guests/linux/thunkgen/libs/<lib>.toml`).
    #[arg(long)]
    config: PathBuf,
    /// The include directory holding the library's headers.
    #[arg(long, default_value = "/usr/include")]
    include: String,
    /// The zig executable (its clang reads the headers).
    #[arg(long, default_value = "zig")]
    zig: PathBuf,
    /// A scratch directory for clang's probe sources.
    #[arg(long)]
    work: PathBuf,
    /// The output directory (the library's files go in `<out>/<lib>/`).
    #[arg(long)]
    out: PathBuf,
    /// Compare with the files in the output directory instead of writing; exit 1 on any difference.
    #[arg(long)]
    check: bool,
    /// Print the hash of the headers under the include directory (the value for `tree_sha256`) and exit.
    #[arg(long)]
    tree_sha256: bool,
}

fn run(cli: Cli) -> Result<bool, Box<dyn std::error::Error>> {
    let text = std::fs::read_to_string(&cli.config)
        .map_err(|e| format!("{}: {e}", cli.config.display()))?;
    let cfg = Config::parse(&text).map_err(|e| format!("{}: {e}", cli.config.display()))?;
    let env = Env {
        zig: cli.zig,
        include: cli.include,
        work: cli.work,
    };
    if cli.tree_sha256 {
        println!("{}", relift_linux_thunkgen::tree_sha256(&cfg, &env)?);
        return Ok(true);
    }
    let files = generate(&cfg, &env)?;
    let dir = cli.out.join(&cfg.library.name);
    let mut same = true;
    if !cli.check {
        std::fs::create_dir_all(&dir).map_err(|e| format!("{}: {e}", dir.display()))?;
    }
    for f in files {
        let path = dir.join(&f.name);
        if cli.check {
            let old = std::fs::read_to_string(&path).unwrap_or_default();
            if old != f.text {
                eprintln!(
                    "relift-thunkgen: {} is stale; regenerate it",
                    path.display()
                );
                same = false;
            }
        } else {
            relift_cache::write_if_changed(&path, f.text.as_bytes())
                .map_err(|e| format!("{}: {e}", path.display()))?;
        }
    }
    Ok(same)
}

fn main() -> ExitCode {
    match run(Cli::parse()) {
        Ok(true) => ExitCode::SUCCESS,
        Ok(false) => ExitCode::FAILURE,
        Err(e) => {
            eprintln!("relift-thunkgen: {e}");
            ExitCode::FAILURE
        }
    }
}
