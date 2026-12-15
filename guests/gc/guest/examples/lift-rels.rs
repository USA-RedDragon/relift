//! Emit each REL of a disc in a separate directory next to the DOL build.
use relift_gc::program::{lift_rel, lift_with_rels};
use relift_gc_formats::disc;
use std::{fs, path::PathBuf};
fn main() -> Result<(), Box<dyn std::error::Error>> {
    let mut args = std::env::args_os().skip(1);
    let mut file = fs::File::open(
        args.next()
            .ok_or("usage: lift-rels game.iso output [main.dol [--dol-only]]")?,
    )?;
    let root = PathBuf::from(args.next().ok_or("missing output directory")?);
    fs::create_dir(&root)?;
    let modules = disc::modules(&mut file)?;
    // The compiler target may differ from the machine doing the lift.
    // Ship the layout beside the C, including for a DOL-only refresh.
    for (name, text) in [
        ("x86_64-elf.rsp", relift_build::FAR_CFLAGS),
        ("x86_64-elf.ld", relift_build::COLD_SCRIPT),
    ] {
        relift_cache::write_if_changed(&root.join(name), text.as_bytes())?;
    }
    if let Some(dol) = args.next() {
        let lifted = lift_with_rels(&fs::read(dol)?, &modules)?;
        let dir = root.join("dol");
        fs::create_dir(&dir)?;
        for f in lifted.output.files {
            relift_cache::write_if_changed(&dir.join(f.name), f.text.as_bytes())?;
        }
        println!(
            "dol functions={} gaps={} failed={} undefined={}",
            lifted.functions,
            lifted.uncovered.len(),
            lifted.failures.len(),
            lifted.output.undefined
        );
        if args.next().is_some_and(|v| v == "--dol-only") {
            return Ok(());
        }
    }
    for (id, b) in modules {
        let lifted = lift_rel(&b).map_err(|e| format!("module {id}: {e}"))?;
        let dir = root.join(id.to_string());
        fs::create_dir(&dir)?;
        for f in lifted.output.files {
            relift_cache::write_if_changed(&dir.join(f.name), f.text.as_bytes())?;
        }
        println!(
            "{id} functions={} gaps={} failed={} undefined={}",
            lifted.functions,
            lifted.uncovered.len(),
            lifted.failures.len(),
            lifted.output.undefined
        );
    }
    Ok(())
}
