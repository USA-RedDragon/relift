//! Writes the native methods' C prototypes and dispatch table
//! (`natives_gen.h`, `natives_gen.c`) from `guests/java/guest/natives.tsv`
//! into the directory given, `runtime/cpus/jvm`.

use std::process::ExitCode;

use relift_java::natives;

fn main() -> ExitCode {
    let Some(dir) = std::env::args_os().nth(1) else {
        eprintln!("usage: relift-java-natives DIR");
        return ExitCode::from(2);
    };
    let dir = std::path::PathBuf::from(dir);
    let files = match (natives::header_c(), natives::table_c()) {
        (Ok(h), Ok(c)) => [(natives::C_HEADER, h), (natives::C_TABLE, c)],
        (Err(e), _) | (_, Err(e)) => {
            eprintln!("natives.tsv line {}: not four fields", e.line);
            return ExitCode::FAILURE;
        }
    };
    for (name, text) in files {
        let p = dir.join(name);
        if let Err(e) = relift_cache::write_if_changed(&p, text.as_bytes()) {
            eprintln!("{}: {e}", p.display());
            return ExitCode::FAILURE;
        }
    }
    ExitCode::SUCCESS
}
