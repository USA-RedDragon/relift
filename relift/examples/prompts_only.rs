//! Makes only the button prompts of a Switch project into a build folder, as `relift build` does, without
//! building: run in the project folder.
//!
//! ```sh
//! cargo run -p relift --example prompts_only -- <import dir> <build dir>
//! ```
//!
//! Writes `<build dir>/prompts/`. Needs the project's `relift.toml` in the current directory.

use std::path::Path;

fn main() -> Result<(), Box<dyn std::error::Error + Send + Sync>> {
    let a: Vec<String> = std::env::args().skip(1).collect();
    let [import, out] = a.as_slice() else {
        return Err("usage: prompts_only <import dir> <build dir>".into());
    };
    let game = relift::projectfile::merged(Path::new("relift.toml"))?;
    let table = relift_prompts::table::Table::from_manifest(&game)?.ok_or("no [prompts] table")?;
    let mut ports = relift_input::native_ports("switch")?;
    let text = std::fs::read_to_string("relift.toml")?;
    ports.extend_from_toml("relift.toml", relift_input::Origin::Game, &text)?;
    let fs =
        relift::switch::prompts::RomfsFiles::open(Path::new(import), table.guest.get("switch"))?;
    let made = relift::prompts::make(&table, &ports, &fs, Path::new(out))?;
    println!(
        "prompts: {} files, {} glyphs, {} pictures",
        made.files, made.glyphs, made.pictures
    );
    Ok(())
}
