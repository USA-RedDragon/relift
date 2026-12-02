//! Makes a build's button prompts from the `[prompts]` table of relift.toml
//! (relift-prompts): the game's files that show buttons, read from the
//! player's own dump, with relift's drawings added, written to `prompts/`
//! beside the program with the overlay the runtime picks from at start
//! (`runtime/core/prompts.c`). Any guest with a file system: the guest
//! reads its files and wraps and unwraps its own file containers
//! ([`Files`]), everything else is here.

use std::path::Path;

use relift_input::{Bindings, PortSet};
use relift_prompts::build::{DRAWN, build_font};
use relift_prompts::font::FontOutlines;
use relift_prompts::overlay::{self, Run};
use relift_prompts::table::Table;

use crate::import::BoxError;

/// The folder beside the program the prompts go in.
pub const DIR: &str = "prompts";

/// How a guest writes a file back after relift changed its content.
pub trait Container {
    /// The file the game reads, holding `content`.
    fn wrap(&self, content: &[u8]) -> Vec<u8>;
    /// Where `bytes` written at `at` of the content lie in [`Container::wrap`]'s output, as runs.
    fn runs(&self, at: usize, bytes: &[u8]) -> Vec<(usize, Vec<u8>)>;
}

/// A guest's file system as the prompts read and write it.
pub trait Files {
    /// The content of the file at `path` in the game's file system (unwrapped from its containers) and how to wrap it
    /// back.
    ///
    /// # Errors
    ///
    /// The file is missing or a container cannot be read.
    fn open(&self, path: &str) -> Result<(Vec<u8>, Box<dyn Container>), BoxError>;
    /// Files the guest must serve changed as well, given each changed file's path and how many bytes its content grew
    /// (a size table): their paths and new bytes.
    ///
    /// # Errors
    ///
    /// Such a file cannot be read or changed.
    fn also(&self, grown: &[(String, i64)]) -> Result<Vec<(String, Vec<u8>)>, BoxError>;
}

/// What [`make`] wrote.
#[derive(Debug, Default)]
pub struct Made {
    /// Files served with prompts.
    pub files: usize,
    /// Glyphs drawn.
    pub glyphs: usize,
}

/// Writes `out/prompts/` for `table`: each font with every family's drawings, its slots, and the files the guest
/// changes with them. `ports` give the default bindings.
///
/// # Errors
///
/// A file cannot be read or made, or `out` cannot be written.
pub fn make(table: &Table, ports: &PortSet, fs: &dyn Files, out: &Path) -> Result<Made, BoxError> {
    let dir = out.join(DIR);
    std::fs::create_dir_all(&dir)?;
    let label = table
        .label_font
        .as_deref()
        .ok_or("[prompts]: label_font names no font for the drawn labels")?;
    let letters = FontOutlines::read(&fs.open(label)?.0).map_err(|e| format!("{label}: {e}"))?;
    let bindings = Bindings::defaults(ports);
    let mut files = Vec::new();
    let mut grown = Vec::new();
    let mut made = Made::default();
    for f in &table.fonts {
        let (content, container) = fs.open(&f.file)?;
        let font = build_font(&content, &f.codes, &letters, &bindings, &DRAWN)
            .map_err(|e| format!("{}: {e}", f.file))?;
        let bytes = container.wrap(&font.font.bytes);
        let name = format!("{}.bin", files.len());
        relift_cache::write_if_changed(&dir.join(&name), &bytes)?;
        grown.push((
            f.file.clone(),
            font.font.bytes.len() as i64 - content.len() as i64,
        ));
        let mut slots = font.slots;
        for s in &mut slots {
            for v in &mut s.variants {
                v.runs = v
                    .runs
                    .iter()
                    .flat_map(|r| container.runs(r.offset as usize, &r.bytes))
                    .map(|(at, bytes)| Run {
                        offset: at as u32,
                        bytes,
                    })
                    .collect();
            }
        }
        made.glyphs += font.added;
        files.push(overlay::File {
            path: f.file.clone(),
            made: name,
            size: bytes.len() as u64,
            slots,
        });
    }
    for (path, bytes) in fs.also(&grown)? {
        let name = format!("{}.bin", files.len());
        relift_cache::write_if_changed(&dir.join(&name), &bytes)?;
        files.push(overlay::File {
            path,
            made: name,
            size: bytes.len() as u64,
            slots: Vec::new(),
        });
    }
    made.files = files.len();
    relift_cache::write_if_changed(&dir.join(overlay::FILE), &overlay::write(&files))?;
    Ok(made)
}
