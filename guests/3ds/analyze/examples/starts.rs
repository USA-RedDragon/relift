//! Prints the function entries and instructions discovery finds in a 3DSX
//! file: `starts <file.3dsx>` writes one `A|T address` line per entry and
//! one `I address` line per instruction, then a summary line on standard
//! error.

use std::process::ExitCode;

fn main() -> ExitCode {
    let Some(path) = std::env::args().nth(1) else {
        eprintln!("usage: starts <file.3dsx>");
        return ExitCode::FAILURE;
    };
    let bytes = match std::fs::read(&path) {
        Ok(b) => b,
        Err(e) => {
            eprintln!("{path}: {e}");
            return ExitCode::FAILURE;
        }
    };
    let program = match relift_3ds_analyze::Program::from_3dsx(&bytes) {
        Ok(p) => p,
        Err(e) => {
            eprintln!("{path}: {e}");
            return ExitCode::FAILURE;
        }
    };
    for r in program.analyze() {
        let u = &program.units[0];
        for l in r.report.functions.keys() {
            println!("{} {:08x}", if l.thumb { 'T' } else { 'A' }, l.addr);
        }
        let insts = r.report.instructions();
        for l in insts.keys() {
            println!("I {:08x}", l.addr);
        }
        let bytes: usize = insts.values().map(|n| usize::from(*n)).sum();
        eprintln!(
            "{}: {} functions, {} instructions ({} bytes of {} in text), {} relocation seeds, {} unresolved, {} svcs, {:?}",
            r.id.name(),
            r.report.functions.len(),
            insts.len(),
            bytes,
            u.text.bytes.len(),
            u.relocated.len(),
            r.report.unresolved.len(),
            r.report.swis.len(),
            r.elapsed
        );
        for x in &r.report.unresolved {
            eprintln!("unresolved {} {} {}", x.at, x.kind.name(), x.detail);
        }
    }
    ExitCode::SUCCESS
}
