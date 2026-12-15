//! List GameCube modules without extracting disc data to disk.
use relift_gc_formats::{disc, rel::Rel};
fn main() -> Result<(), Box<dyn std::error::Error>> {
    let mut file = std::fs::File::open(
        std::env::args_os()
            .nth(1)
            .ok_or("usage: rel-list game.iso")?,
    )?;
    for (id, b) in disc::modules(&mut file)? {
        let m = Rel::parse(&b)?;
        let text: u64 = m
            .sections
            .iter()
            .filter(|s| s.text)
            .map(|s| u64::from(s.size))
            .sum();
        println!(
            "{id}: v{} text={text} imports={}",
            m.version,
            m.imports.len()
        );
    }
    Ok(())
}
