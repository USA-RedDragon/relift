//! `relift-zxfile`: print what a ZX Spectrum or Amstrad CPC tape, snapshot,
//! disk or ROM file is.

use std::io::Write;
use std::path::PathBuf;
use std::process::ExitCode;

use clap::{Parser, Subcommand};
use relift_zx_tools::{describe, input, print_json, render_text, run};

/// Inspect ZX Spectrum and Amstrad CPC files.
#[derive(Parser, Debug)]
#[command(name = "relift-zxfile", version)]
struct Cli {
    #[command(subcommand)]
    command: Command,
}

#[derive(Subcommand, Debug)]
enum Command {
    /// Print the kind, machine and details of a file.
    Info {
        /// The file, or - for stdin.
        file: PathBuf,
        /// Print JSON.
        #[arg(long)]
        json: bool,
    },
}

fn main() -> ExitCode {
    run::<Cli>("relift-zxfile", |cli| match cli.command {
        Command::Info { file, json } => {
            let bytes = input(&file)?;
            let name = file.to_string_lossy();
            let v = describe(&bytes, &name).map_err(|e| format!("{}: {e}", file.display()))?;
            if json {
                print_json(&v)
            } else {
                std::io::stdout()
                    .lock()
                    .write_all(render_text(&v).as_bytes())?;
                Ok(())
            }
        }
    })
}
