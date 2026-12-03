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
    /// The offsets of a texture archive's content a copy the game loads for its GPU may start at (its start, and
    /// where its texture data begins when the game hands only that to the GPU); none when the guest has none.
    fn loaded_starts(&self, path: &str, content: &[u8]) -> Vec<u32> {
        let _ = (path, content);
        Vec::new()
    }
    /// The size (width, height) of texture `name` of the texture archive `content` (the file at `path`).
    ///
    /// # Errors
    ///
    /// The guest has no texture archives of this kind, or the archive has no such texture.
    fn texture_size(&self, path: &str, content: &[u8], name: &str) -> Result<(u32, u32), BoxError> {
        let _ = (content, name);
        Err(format!("{path}: this guest reads no texture archives").into())
    }
    /// Texture `name`'s pixels as RGBA (4 bytes a pixel, row-major).
    ///
    /// # Errors
    ///
    /// As [`Files::texture_size`], or its format cannot be read.
    fn texture_pixels(&self, path: &str, content: &[u8], name: &str) -> Result<Vec<u8>, BoxError> {
        let _ = (content, name);
        Err(format!("{path}: this guest reads no texture archives").into())
    }
    /// The runs of `content` that make texture `name` show `rgba` (its size, 4 bytes a pixel), in its own format.
    ///
    /// # Errors
    ///
    /// As [`Files::texture_size`], or its format cannot be written.
    fn texture_runs(
        &self,
        path: &str,
        content: &[u8],
        name: &str,
        rgba: &[u8],
    ) -> Result<Vec<(usize, Vec<u8>)>, BoxError> {
        let _ = (content, name, rgba);
        Err(format!("{path}: this guest writes no texture archives").into())
    }
}

/// Bytes of `content` to know a loaded copy by: up to 4 runs of 64 bytes, past the last anchor (all of them are in a
/// copy whichever anchor it starts at), spread over the rest, none in a live run of any slot and none all one byte.
pub fn samples_outside(content: &[u8], anchors: &[u32], slots: &[overlay::Slot]) -> Vec<Run> {
    const LEN: usize = 64;
    let from = anchors.iter().copied().max().unwrap_or(0) as usize;
    let written: Vec<(usize, usize)> = slots
        .iter()
        .flat_map(|s| &s.variants)
        .flat_map(|v| &v.live)
        .map(|r| (r.offset as usize, r.offset as usize + r.bytes.len()))
        .collect();
    let mut out = Vec::new();
    if content.len() < from + LEN {
        return out;
    }
    let span = content.len() - from - LEN;
    for k in 0..64 {
        if out.len() == 4 {
            break;
        }
        let at = from + span * (2 * k + 1) / 128;
        let bytes = &content[at..at + LEN];
        if written.iter().any(|&(a, b)| at < b && a < at + LEN)
            || bytes.iter().all(|&b| b == bytes[0])
        {
            continue;
        }
        out.push(Run {
            offset: at as u32,
            bytes: bytes.to_vec(),
        });
    }
    out
}

/// A PNG of the project as RGBA (4 bytes a pixel), with its size.
fn read_png(path: &Path) -> Result<(Vec<u8>, u32, u32), BoxError> {
    let f = std::io::BufReader::new(
        std::fs::File::open(path).map_err(|e| format!("{}: {e}", path.display()))?,
    );
    let mut d = png::Decoder::new(f);
    d.set_transformations(png::Transformations::EXPAND | png::Transformations::STRIP_16);
    let mut r = d
        .read_info()
        .map_err(|e| format!("{}: {e}", path.display()))?;
    let mut buf = vec![0u8; r.output_buffer_size().ok_or("png: too large")?];
    let info = r
        .next_frame(&mut buf)
        .map_err(|e| format!("{}: {e}", path.display()))?;
    let n = (info.width * info.height) as usize;
    let rgba: Vec<u8> = match info.color_type {
        png::ColorType::Rgba => buf[..n * 4].to_vec(),
        png::ColorType::Rgb => buf[..n * 3]
            .chunks(3)
            .flat_map(|p| [p[0], p[1], p[2], 255])
            .collect(),
        png::ColorType::Grayscale => buf[..n].iter().flat_map(|&g| [g, g, g, 255]).collect(),
        png::ColorType::GrayscaleAlpha => buf[..n * 2]
            .chunks(2)
            .flat_map(|p| [p[0], p[0], p[0], p[1]])
            .collect(),
        png::ColorType::Indexed => {
            return Err(format!("{}: palette left after expanding", path.display()).into());
        }
    };
    Ok((rgba, info.width, info.height))
}

/// The image with each grey (its RGB mean) given the colour `table` has for it, blended between the two given
/// greys around it and the ends' colours past them; alpha kept.
pub fn recolor(rgba: &mut [u8], table: &[(u8, [u8; 3])]) {
    if table.is_empty() {
        return;
    }
    for p in rgba.chunks_mut(4) {
        let g = (f32::from(p[0]) + f32::from(p[1]) + f32::from(p[2])) / 3.0;
        let hi = table.iter().position(|e| f32::from(e.0) >= g);
        let c: [f32; 3] = match hi {
            Some(0) => table[0].1.map(f32::from),
            None => table[table.len() - 1].1.map(f32::from),
            Some(i) => {
                let (a, b) = (table[i - 1], table[i]);
                let t = (g - f32::from(a.0)) / (f32::from(b.0) - f32::from(a.0));
                std::array::from_fn(|k| {
                    f32::from(a.1[k]) + (f32::from(b.1[k]) - f32::from(a.1[k])) * t
                })
            }
        };
        for k in 0..3 {
            p[k] = c[k].round().clamp(0.0, 255.0) as u8;
        }
    }
}

/// The game's own pixels `game` kept inside the boxes, under `rgba` (the lighter of the two per channel).
pub fn keep_under(rgba: &mut [u8], game: &[u8], width: u32, boxes: &[[u32; 4]]) {
    let w = width as usize;
    for (i, (p, g)) in rgba.chunks_mut(4).zip(game.chunks(4)).enumerate() {
        let (x, y) = ((i % w) as u32, (i / w) as u32);
        if boxes
            .iter()
            .any(|b| x >= b[0] && x < b[2] && y >= b[1] && y < b[3])
        {
            for k in 0..4 {
                p[k] = p[k].max(g[k]);
            }
        }
    }
}

/// What [`make`] wrote.
#[derive(Debug, Default)]
pub struct Made {
    /// Files served with prompts.
    pub files: usize,
    /// Glyphs drawn.
    pub glyphs: usize,
    /// Pictures put in texture archives.
    pub pictures: usize,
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
        let font = build_font(&content, &f.codes, &f.families, &letters, &bindings, &DRAWN)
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
            anchors: Vec::new(),
            samples: Vec::new(),
            slots,
        });
    }
    let mut archives: Vec<&str> = table.diagrams.iter().map(|d| d.file.as_str()).collect();
    archives.dedup();
    for path in archives
        .iter()
        .copied()
        .collect::<std::collections::BTreeSet<_>>()
    {
        let (content, container) = fs.open(path)?;
        let mut slots = Vec::new();
        for d in table.diagrams.iter().filter(|d| d.file == path) {
            let family = relift_prompts::art::Family::ALL
                .iter()
                .find(|f| f.name() == d.family)
                .ok_or_else(|| format!("prompts.diagram {path}: `{}` is not a family", d.family))?;
            let (mut runs, mut live) = (Vec::new(), Vec::new());
            for (name, pic) in &d.textures {
                let (mut rgba, w, h) = read_png(Path::new(&pic.image))?;
                let size = fs.texture_size(path, &content, name)?;
                if (w, h) != size {
                    return Err(format!(
                        "prompts.diagram {path}: {} is {w}x{h}, the texture {name} {}x{}",
                        pic.image, size.0, size.1
                    )
                    .into());
                }
                recolor(&mut rgba, &pic.recolor);
                if !pic.keep.is_empty() {
                    keep_under(
                        &mut rgba,
                        &fs.texture_pixels(path, &content, name)?,
                        w,
                        &pic.keep,
                    );
                }
                for (at, bytes) in fs.texture_runs(path, &content, name, &rgba)? {
                    live.push(Run {
                        offset: at as u32,
                        bytes: bytes.clone(),
                    });
                    runs.extend(
                        container
                            .runs(at, &bytes)
                            .into_iter()
                            .map(|(at, bytes)| Run {
                                offset: at as u32,
                                bytes,
                            }),
                    );
                }
            }
            made.pictures += d.textures.len();
            let own = live
                .iter()
                .map(|r| Run {
                    offset: r.offset,
                    bytes: content[r.offset as usize..r.offset as usize + r.bytes.len()].to_vec(),
                })
                .collect();
            slots.push(overlay::Slot {
                port: "p1".into(),
                controls: Vec::new(),
                code: 0,
                own: 0,
                variants: vec![
                    overlay::Variant {
                        family: *family as u8,
                        inputs: Vec::new(),
                        code: 0,
                        runs,
                        live,
                    },
                    overlay::Variant {
                        family: overlay::OWN,
                        inputs: Vec::new(),
                        code: 0,
                        runs: Vec::new(),
                        live: own,
                    },
                ],
            });
        }
        let anchors = fs.loaded_starts(path, &content);
        let samples = samples_outside(&content, &anchors, &slots);
        let bytes = container.wrap(&content);
        let name = format!("{}.bin", files.len());
        relift_cache::write_if_changed(&dir.join(&name), &bytes)?;
        files.push(overlay::File {
            path: path.to_string(),
            made: name,
            size: bytes.len() as u64,
            anchors,
            samples,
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
            anchors: Vec::new(),
            samples: Vec::new(),
            slots: Vec::new(),
        });
    }
    made.files = files.len();
    relift_cache::write_if_changed(&dir.join(overlay::FILE), &overlay::write(&files))?;
    Ok(made)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn recolor_blends_between_the_given_greys_and_keeps_alpha() {
        let mut px = vec![
            0, 0, 0, 255, 50, 50, 50, 128, 100, 100, 100, 7, 250, 250, 250, 0,
        ];
        recolor(&mut px, &[(0, [10, 20, 30]), (100, [110, 220, 30])]);
        assert_eq!(
            px,
            [
                10, 20, 30, 255, 60, 120, 30, 128, 110, 220, 30, 7, 110, 220, 30, 0
            ]
        );
    }

    #[test]
    fn the_games_pixels_stay_only_inside_the_boxes() {
        let mut img = vec![0u8; 4 * 4];
        let game = vec![200u8; 4 * 4];
        keep_under(&mut img, &game, 2, &[[0, 0, 1, 2]]);
        assert_eq!(
            img.chunks(4).map(|p| p[0]).collect::<Vec<_>>(),
            [200, 0, 200, 0]
        );
    }
}
