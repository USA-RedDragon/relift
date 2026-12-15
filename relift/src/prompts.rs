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

/// A host input as the runtime reports it (kind, half, value).
type Wire = (u8, i8, u16);

/// The folder beside the program the prompts go in.
pub const DIR: &str = "prompts";

/// How a guest writes a file back after relift changed its content.
pub trait Container {
    /// The file the game reads, holding `content`.
    ///
    /// # Errors
    ///
    /// The container cannot be written.
    fn wrap(&self, content: &[u8]) -> Result<Vec<u8>, BoxError>;
    /// The path the game's file system serves the wrapped file at, given the path the table names (a container
    /// kept in a larger file serves a replacement of that file).
    fn served(&self, path: &str) -> String {
        path.to_string()
    }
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

    /// Read the source of the drawn labels without rewrapping it.
    ///
    /// # Errors
    /// The font cannot be read or decoded.
    fn label(&self, path: &str) -> Result<Vec<u8>, BoxError> {
        Ok(self.open(path)?.0)
    }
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
    /// Layouts whose parts follow the controls.
    pub places: usize,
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
    let letters = match (
        &table.label_font,
        table.fonts.is_empty() && table.icons.is_empty(),
    ) {
        (Some(label), _) => {
            FontOutlines::read(&fs.label(label)?).map_err(|e| format!("{label}: {e}"))?
        }
        (None, true) => FontOutlines {
            units_per_em: 1000,
            glyphs: Vec::new(),
            cmap: Default::default(),
        },
        (None, false) => {
            return Err("[prompts]: label_font names no font for the drawn labels".into());
        }
    };
    let bindings = Bindings::defaults(ports);
    let mut files = Vec::new();
    let mut grown = Vec::new();
    let mut made = Made::default();
    let mut advances = Vec::new();
    for f in &table.fonts {
        let (content, container) = fs.open(&f.file)?;
        let font = build_font(
            &content,
            &f.codes,
            &f.families,
            &letters,
            &bindings,
            &DRAWN,
            table.box_fit,
        )
        .map_err(|e| format!("{}: {e}", f.file))?;
        let bytes = container.wrap(&font.font.bytes)?;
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
        advances.extend(font.advances);
        files.push(overlay::File {
            path: container.served(&f.file),
            made: name,
            size: bytes.len() as u64,
            seek: false,
            base: true,
            anchors: Vec::new(),
            samples: Vec::new(),
            slots,
        });
    }
    let archives = table
        .diagrams
        .iter()
        .map(|d| d.file.as_str())
        .chain(table.icons.iter().map(|i| i.file.as_str()));
    for path in archives.collect::<std::collections::BTreeSet<_>>() {
        let (content, container) = fs.open(path)?;
        let mut slots = Vec::new();
        for group in table.icons.iter().filter(|i| i.file == path) {
            use relift_prompts::{build, icon};
            let style: icon::Style = toml::from_str(&std::fs::read_to_string(&group.style)?)
                .map_err(|e| format!("{}: {e}", group.style))?;
            let size = (style.width as usize, style.height as usize);
            if !(1..=1024).contains(&size.0)
                || !(1..=1024).contains(&size.1)
                || style.width != size.0 as f32
                || style.height != size.1 as f32
            {
                return Err(format!(
                    "{}: button dimensions must be whole pixels from 1 to 1024",
                    group.style
                )
                .into());
            }
            let mut images = Vec::new();
            for family in DRAWN {
                for input in build::inputs_of(family, false) {
                    if let Some(px) =
                        icon::pixels(family, input, Some((&letters, &style)), size, group.ink)
                    {
                        images.push((family, input, px));
                    }
                }
            }
            for (name, control) in &group.textures {
                let (w, h) = fs.texture_size(path, &content, name)?;
                if (w as usize, h as usize) != size {
                    return Err(format!(
                        "{path}: {name} is {w}x{h}, expected {}x{}",
                        size.0, size.1
                    )
                    .into());
                }
                let list = bindings
                    .get(&control.port, &control.control)
                    .ok_or_else(|| {
                        format!(
                            "{path}: unknown button {}.{}",
                            control.port, control.control
                        )
                    })?;
                let mut variants = Vec::new();
                for (family, input, px) in &images {
                    let mut live = Vec::new();
                    let mut runs = Vec::new();
                    for (at, bytes) in fs.texture_runs(path, &content, name, px)? {
                        for (offset, part) in container.runs(at, &bytes) {
                            runs.push(Run {
                                offset: offset.try_into()?,
                                bytes: part,
                            });
                        }
                        live.push(Run {
                            offset: at.try_into()?,
                            bytes,
                        });
                    }
                    let v = overlay::Variant {
                        family: *family as u8,
                        inputs: vec![input.wire()],
                        code: 0,
                        runs,
                        live,
                    };
                    if build::prompt_of(list, !family.is_pad(), 0) == Some(*input) {
                        variants.push(overlay::Variant {
                            inputs: Vec::new(),
                            ..v.clone()
                        });
                    }
                    variants.push(v);
                    made.pictures += 1;
                }
                let mut own = variants.first().ok_or("no drawable buttons")?.live.clone();
                for run in &mut own {
                    let at = run.offset as usize;
                    let end = at + run.bytes.len();
                    run.bytes.copy_from_slice(
                        content
                            .get(at..end)
                            .ok_or("button outside texture archive")?,
                    );
                }
                variants.push(overlay::Variant {
                    family: overlay::OWN,
                    inputs: Vec::new(),
                    code: 0,
                    runs: Vec::new(),
                    live: own,
                });
                slots.push(overlay::Slot {
                    port: control.port.clone(),
                    controls: vec![(control.control.clone(), 0)],
                    code: 0,
                    own: 0,
                    add: false,
                    variants,
                });
            }
        }
        for d in table.diagrams.iter().filter(|d| d.file == path) {
            let family = relift_prompts::art::Family::ALL
                .iter()
                .find(|f| f.name() == d.family)
                .ok_or_else(|| format!("prompts.diagram {path}: `{}` is not a family", d.family))?;
            let rgba_of =
                |name: &str, pic: &relift_prompts::table::Picture| -> Result<Vec<u8>, BoxError> {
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
                    Ok(rgba)
                };
            let to_runs = |live: Vec<Run>| -> (Vec<Run>, Vec<Run>) {
                let runs = live
                    .iter()
                    .flat_map(|r| container.runs(r.offset as usize, &r.bytes))
                    .map(|(at, bytes)| Run {
                        offset: at as u32,
                        bytes,
                    })
                    .collect();
                (runs, live)
            };
            let encode = |name: &str, rgba: &[u8]| -> Result<Vec<Run>, BoxError> {
                Ok(fs
                    .texture_runs(path, &content, name, rgba)?
                    .into_iter()
                    .map(|(at, bytes)| Run {
                        offset: at as u32,
                        bytes,
                    })
                    .collect())
            };
            let picture = |name: &str,
                           pic: &relift_prompts::table::Picture|
             -> Result<(Vec<Run>, Vec<Run>), BoxError> {
                Ok(to_runs(encode(name, &rgba_of(name, pic)?)?))
            };
            let own_of = |live: &[Run]| -> Vec<Run> {
                let mut spans: Vec<(u32, usize)> =
                    live.iter().map(|r| (r.offset, r.bytes.len())).collect();
                spans.sort_unstable();
                spans.dedup();
                spans
                    .into_iter()
                    .map(|(at, len)| Run {
                        offset: at,
                        bytes: content[at as usize..at as usize + len].to_vec(),
                    })
                    .collect()
            };
            let own_variant = |live: Vec<Run>| overlay::Variant {
                family: overlay::OWN,
                inputs: Vec::new(),
                code: 0,
                runs: Vec::new(),
                live,
            };
            let (mut runs, mut live) = (Vec::new(), Vec::new());
            for (name, pic) in d
                .textures
                .iter()
                .filter(|(n, _)| !d.bound.iter().any(|b| &b.texture == *n && !b.over))
            {
                let (r, l) = picture(name, pic)?;
                runs.extend(r);
                live.extend(l);
                made.pictures += 1;
            }
            let own = own_of(&live);
            slots.push(overlay::Slot {
                port: "p1".into(),
                controls: Vec::new(),
                code: 0,
                own: 0,
                add: false,
                variants: vec![
                    overlay::Variant {
                        family: *family as u8,
                        inputs: Vec::new(),
                        code: 0,
                        runs,
                        live,
                    },
                    own_variant(own),
                ],
            });
            for b in &d.bound {
                let name = b.texture.as_str();
                let inputs: Vec<(&str, u16)> = relift_input::host_names()
                    .iter()
                    .filter(|n| n.device == relift_input::Device::Gamepad && !n.axis)
                    .filter_map(|n| Some((n.name.as_str(), u16::try_from(n.value).ok()?)))
                    .filter(|(n, _)| Path::new(&b.images.replace("{input}", n)).is_file())
                    .collect();
                let image = |n: &str| relift_prompts::table::Picture {
                    image: b.images.replace("{input}", n),
                    recolor: Vec::new(),
                    keep: Vec::new(),
                };
                let mut variants = Vec::new();
                if b.over {
                    let base = rgba_of(name, &d.textures[name])?;
                    let base_enc = encode(name, &base)?;
                    let over = |n: &str| -> Result<Vec<Run>, BoxError> {
                        let mut px = rgba_of(name, &image(n))?;
                        for (p, q) in px.iter_mut().zip(&base) {
                            *p = (*p).max(*q);
                        }
                        encode(name, &px)
                    };
                    let default = bindings
                        .get(&b.port, &b.control)
                        .and_then(|l| relift_prompts::build::prompt_of(l, false, 0))
                        .and_then(|i| match i {
                            relift_prompts::art::Input::Button(v) => {
                                inputs.iter().find(|x| x.1 == v).map(|x| x.0)
                            }
                            _ => None,
                        });
                    let mut encs: Vec<(Vec<Wire>, Vec<Run>)> = Vec::new();
                    if let Some(n) = default {
                        encs.push((Vec::new(), over(n)?));
                    }
                    for &(n, v) in &inputs {
                        encs.push((vec![relift_prompts::art::Input::Button(v).wire()], over(n)?));
                    }
                    const GRAIN: usize = 16;
                    let mut changed: std::collections::BTreeSet<usize> = Default::default();
                    for (_, enc) in &encs {
                        for (r, br) in enc.iter().zip(&base_enc) {
                            for (g, (x, y)) in r
                                .bytes
                                .chunks(GRAIN)
                                .zip(br.bytes.chunks(GRAIN))
                                .enumerate()
                            {
                                if x != y {
                                    changed.insert(r.offset as usize + g * GRAIN);
                                }
                            }
                        }
                    }
                    let only = |enc: &[Run]| -> Vec<Run> {
                        let mut out: Vec<Run> = Vec::new();
                        for r in enc {
                            for (g, x) in r.bytes.chunks(GRAIN).enumerate() {
                                let at = r.offset as usize + g * GRAIN;
                                if !changed.contains(&at) {
                                    continue;
                                }
                                match out.last_mut() {
                                    Some(l) if l.offset as usize + l.bytes.len() == at => {
                                        l.bytes.extend_from_slice(x)
                                    }
                                    _ => out.push(Run {
                                        offset: at as u32,
                                        bytes: x.to_vec(),
                                    }),
                                }
                            }
                        }
                        out
                    };
                    for (ins, enc) in &encs {
                        let (runs, live) = to_runs(only(enc));
                        variants.push(overlay::Variant {
                            family: *family as u8,
                            inputs: ins.clone(),
                            code: 0,
                            runs,
                            live,
                        });
                        made.pictures += 1;
                    }
                } else {
                    if let Some(pic) = d.textures.get(name) {
                        let (runs, live) = picture(name, pic)?;
                        variants.push(overlay::Variant {
                            family: *family as u8,
                            inputs: Vec::new(),
                            code: 0,
                            runs,
                            live,
                        });
                        made.pictures += 1;
                    }
                    for &(n, v) in &inputs {
                        let (runs, live) = picture(name, &image(n))?;
                        variants.push(overlay::Variant {
                            family: *family as u8,
                            inputs: vec![relift_prompts::art::Input::Button(v).wire()],
                            code: 0,
                            runs,
                            live,
                        });
                        made.pictures += 1;
                    }
                }
                if variants.is_empty() {
                    return Err(format!(
                        "prompts.diagram {path}: {name}: no picture of {}",
                        b.images
                    )
                    .into());
                }
                let all_live: Vec<Run> = variants
                    .iter()
                    .flat_map(|v| v.live.iter().cloned())
                    .collect();
                variants.push(own_variant(own_of(&all_live)));
                slots.push(overlay::Slot {
                    port: b.port.clone(),
                    controls: vec![(b.control.clone(), 0)],
                    code: 0,
                    own: 0,
                    add: false,
                    variants,
                });
            }
        }
        // Identity and live runs are per asset, at offsets of its decoded content; only `runs` lie at served-file
        // offsets (the container maps them), so a packed asset keeps both.
        let anchors = fs.loaded_starts(path, &content);
        let samples = samples_outside(&content, &anchors, &slots);
        let bytes = container.wrap(&content)?;
        let name = format!("{}.bin", files.len());
        relift_cache::write_if_changed(&dir.join(&name), &bytes)?;
        files.push(overlay::File {
            path: container.served(path),
            made: name,
            size: bytes.len() as u64,
            seek: false,
            base: true,
            anchors,
            samples,
            slots,
        });
    }
    let mut layouts: Vec<&str> = table
        .places
        .iter()
        .map(|p| p.file.as_str())
        .chain(table.spacing.iter().map(|s| s.file.as_str()))
        .collect();
    layouts.sort_unstable();
    layouts.dedup();
    for path in layouts {
        if files.iter().any(|f: &overlay::File| f.path == path) {
            return Err(format!(
                "[prompts]: {path} is a font or texture archive as well as a layout"
            )
            .into());
        }
        let (content, container) = fs.open(path)?;
        let mut slots = Vec::new();
        for p in table.places.iter().filter(|p| p.file == path) {
            slots.push(
                relift_prompts::places::slot(p, &content)
                    .map_err(|e| format!("prompts.places {path}: {e}"))?,
            );
            made.places += 1;
        }
        for s in table.spacing.iter().filter(|s| s.file == path) {
            slots.extend(
                relift_prompts::spacing::slots(s, &content, &advances)
                    .map_err(|e| format!("prompts.spacing {path}: {e}"))?,
            );
            made.places += 1;
        }
        for slot in &mut slots {
            for v in &mut slot.variants {
                let mut runs = Vec::new();
                for r in &v.runs {
                    let mapped = container.runs(r.offset as usize, &r.bytes);
                    if slot.add && (mapped.len() != 1 || mapped[0].1 != r.bytes) {
                        return Err(format!(
                            "prompts.spacing {path}: the float at {:#x} is not stored as is in the file",
                            r.offset
                        )
                        .into());
                    }
                    runs.extend(mapped.into_iter().map(|(at, bytes)| Run {
                        offset: at as u32,
                        bytes,
                    }));
                }
                v.runs = runs;
            }
        }
        const HEAD: usize = 32;
        let head_free = slots
            .iter()
            .flat_map(|s| &s.variants)
            .flat_map(|v| &v.live)
            .all(|r| r.offset as usize >= HEAD);
        let samples = if head_free && content.len() >= HEAD {
            vec![Run {
                offset: 0,
                bytes: content[..HEAD].to_vec(),
            }]
        } else {
            Vec::new()
        };
        let bytes = container.wrap(&content)?;
        let name = format!("{}.bin", files.len());
        relift_cache::write_if_changed(&dir.join(&name), &bytes)?;
        files.push(overlay::File {
            path: container.served(path),
            made: name,
            size: bytes.len() as u64,
            seek: true,
            base: true,
            anchors: vec![0],
            samples,
            slots,
        });
    }
    // Assets served as one file stay separate entries (own identity and live runs); the first supplies the made
    // file, the rest repeat its name and size and apply their runs to it.
    for i in 1..files.len() {
        if let Some(first) = files[..i].iter().position(|m| m.path == files[i].path) {
            let (made, size) = (files[first].made.clone(), files[first].size);
            let f = &mut files[i];
            f.base = false;
            f.made = made;
            f.size = size;
        }
    }
    for (path, bytes) in fs.also(&grown)? {
        let name = format!("{}.bin", files.len());
        relift_cache::write_if_changed(&dir.join(&name), &bytes)?;
        files.push(overlay::File {
            path,
            made: name,
            size: bytes.len() as u64,
            seek: false,
            base: true,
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

    struct NoFiles;

    impl Files for NoFiles {
        fn open(&self, path: &str) -> Result<(Vec<u8>, Box<dyn Container>), BoxError> {
            Err(format!("{path}: no files here").into())
        }
        fn also(&self, _: &[(String, i64)]) -> Result<Vec<(String, Vec<u8>)>, BoxError> {
            Ok(Vec::new())
        }
    }

    #[test]
    fn a_table_with_no_fonts_needs_no_label_font() {
        let dir =
            std::env::temp_dir().join(format!("relift-prompts-nolabel-{}", std::process::id()));
        let table = Table::default();
        let ports = relift_input::native_ports("switch").unwrap();
        let made = make(&table, &ports, &NoFiles, &dir).unwrap();
        assert_eq!(made.files, 0);
        let _ = std::fs::remove_dir_all(&dir);
    }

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

    /// A fake game: two decoded assets (members) kept in one packed archive, served as one replacement file.
    struct Packed;

    const MEMBER: usize = 8192;
    const TEX_AT: usize = 128;
    const HEAD_LEN: usize = 16;

    fn member(name: &str) -> Vec<u8> {
        let seed: u32 = if name == "a.bin" { 7 } else { 91 };
        (0..MEMBER as u32)
            .map(|i| (i.wrapping_mul(2_654_435_761).wrapping_add(seed * 977) >> 11) as u8 | 1)
            .collect()
    }

    fn base_of(name: &str) -> usize {
        HEAD_LEN + if name == "a.bin" { 0 } else { MEMBER }
    }

    struct At(usize);

    impl Container for At {
        fn wrap(&self, content: &[u8]) -> Result<Vec<u8>, BoxError> {
            let mut out = vec![0xEE; HEAD_LEN + 2 * MEMBER];
            out[self.0..self.0 + MEMBER].copy_from_slice(content);
            Ok(out)
        }
        fn served(&self, _: &str) -> String {
            "arc.pak".into()
        }
        fn runs(&self, at: usize, bytes: &[u8]) -> Vec<(usize, Vec<u8>)> {
            vec![(self.0 + at, bytes.to_vec())]
        }
    }

    impl Files for Packed {
        fn open(&self, path: &str) -> Result<(Vec<u8>, Box<dyn Container>), BoxError> {
            if path == "bold.otf" {
                use relift_prompts::font::{NewGlyph, new_font};
                use relift_prompts::outline::Outline;
                let glyph = NewGlyph {
                    name: "stem".into(),
                    outline: Outline::rounded_rect(10.0, 0.0, 140.0, 700.0, 0.0),
                    advance: 220,
                };
                let codes = "HABXYLRT12".chars().map(|c| (u32::from(c), 1)).collect();
                return Ok((
                    new_font(1000, 800, -200, &[glyph], &codes).unwrap(),
                    Box::new(At(0)),
                ));
            }
            Ok((member(path), Box::new(At(base_of(path)))))
        }
        fn also(&self, _: &[(String, i64)]) -> Result<Vec<(String, Vec<u8>)>, BoxError> {
            Ok(Vec::new())
        }
        fn loaded_starts(&self, _: &str, _: &[u8]) -> Vec<u32> {
            vec![0]
        }
        fn texture_size(&self, _: &str, _: &[u8], name: &str) -> Result<(u32, u32), BoxError> {
            Ok(if name == "Accept" { (32, 32) } else { (2, 2) })
        }
        fn texture_runs(
            &self,
            _: &str,
            _: &[u8],
            _: &str,
            rgba: &[u8],
        ) -> Result<Vec<(usize, Vec<u8>)>, BoxError> {
            Ok(vec![(TEX_AT, rgba.to_vec())])
        }
    }

    #[test]
    fn a_drawn_texture_has_rebindable_pad_and_keyboard_variants() {
        let dir = std::env::temp_dir().join(format!("relift-icons-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let style = dir.join("style.toml");
        relift_cache::write_if_changed(
            &style,
            br#"
            width = 32.0
            height = 32.0
            disc = 30.0
            letter = { cap = 15.0, stem = 3.0, most = 18.0 }
            pair = { cap = 14.0, stem = 2.7, most = 22.0 }
            symbol = { span = 14.0, stroke = 3.0 }
            bumper = { width = 29.0, height = 25.0, outer = 8.0, inner = 0.0 }
            trigger = { width = 29.0, height = 25.0, outer = 12.0, inner = 5.0 }
        "#,
        )
        .unwrap();
        let doc = format!(
            r#"[prompts]
            label_font = "bold.otf"
            [[prompts.icons]]
            file = "a.bin"
            style = '{}'
            channels = "mask"
            textures = {{ Accept = "a" }}
        "#,
            style.display()
        );
        let table = Table::from_manifest(&doc.parse().unwrap())
            .unwrap()
            .unwrap();
        let ports = relift_input::native_ports("switch").unwrap();
        let made = make(&table, &ports, &Packed, &dir).unwrap();
        let files =
            overlay::read(&std::fs::read(dir.join(DIR).join(overlay::FILE)).unwrap()).unwrap();
        std::fs::remove_dir_all(dir).unwrap();
        assert_eq!(made.files, 1);
        let slot = &files[0].slots[0];
        assert_eq!(slot.controls, [("a".to_string(), 0)]);
        for family in DRAWN {
            let variants: Vec<_> = slot
                .variants
                .iter()
                .filter(|v| v.family == family as u8 && !v.inputs.is_empty())
                .collect();
            assert!(variants.len() >= 10);
            let v = variants[0];
            assert_eq!(v.live[0].bytes.len(), 32 * 32 * 4);
            assert_eq!(v.runs[0].offset as usize, HEAD_LEN + TEX_AT);
            assert!(
                v.live[0]
                    .bytes
                    .as_chunks::<4>()
                    .0
                    .iter()
                    .any(|p| p[3] > 128)
            );
        }
    }

    fn png_of(dir: &Path, name: &str, grey: u8) -> String {
        let path = dir.join(name);
        let mut data = Vec::new();
        let mut enc = png::Encoder::new(&mut data, 2, 2);
        enc.set_color(png::ColorType::Rgba);
        enc.set_depth(png::BitDepth::Eight);
        let mut w = enc.write_header().unwrap();
        w.write_image_data(&[grey; 16]).unwrap();
        w.finish().unwrap();
        relift_cache::write_if_changed(&path, &data).unwrap();
        path.to_string_lossy().into_owned()
    }

    /// Two decoded assets in one packed archive: each keeps its own identity (anchors, samples) and live runs at
    /// offsets of its decoded content, while the overlay runs lie at archive offsets.
    #[test]
    fn packed_assets_keep_live_runs_and_identity_apart_from_archive_runs() {
        let dir =
            std::env::temp_dir().join(format!("relift-prompts-packed-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let pic = |n: &str, g: u8| relift_prompts::table::Picture {
            image: png_of(&dir, n, g),
            recolor: Vec::new(),
            keep: Vec::new(),
        };
        let diagram = |file: &str, g: u8| relift_prompts::table::Diagram {
            file: file.into(),
            family: "xbox".into(),
            textures: [("tex".to_string(), pic(&format!("{file}.png"), g))].into(),
            bound: Vec::new(),
        };
        let table = Table {
            diagrams: vec![diagram("a.bin", 40), diagram("b.bin", 200)],
            ..Table::default()
        };
        let ports = relift_input::native_ports("switch").unwrap();
        make(&table, &ports, &Packed, &dir).unwrap();
        let files =
            overlay::read(&std::fs::read(dir.join(DIR).join(overlay::FILE)).unwrap()).unwrap();
        let _ = std::fs::remove_dir_all(&dir);
        let live: Vec<(&overlay::File, &Run)> = files
            .iter()
            .flat_map(|f| {
                f.slots
                    .iter()
                    .flat_map(|s| &s.variants)
                    .flat_map(|v| v.live.iter())
                    .map(move |r| (f, r))
            })
            .collect();
        // every asset's live runs survive, at decoded-content offsets (not archive offsets)
        for (name, grey) in [("a.bin", 40u8), ("b.bin", 200u8)] {
            let mine: Vec<_> = live
                .iter()
                .filter(|(_, r)| r.offset as usize == TEX_AT && r.bytes == vec![grey; 16])
                .collect();
            assert_eq!(
                mine.len(),
                1,
                "{name}: its live run is at its decoded offset {TEX_AT}"
            );
            // and the entry carrying it can be told from the other asset's: its samples read as this asset's bytes
            let (f, _) = mine[0];
            assert!(
                f.samples
                    .iter()
                    .any(|s| member(name)[s.offset as usize..][..s.bytes.len()] == s.bytes[..]),
                "{name}: its entry has samples of this asset's decoded bytes"
            );
            assert!(
                f.anchors.contains(&0),
                "{name}: its entry has the asset's own anchors"
            );
        }
        // the archive overlay runs stay at archive offsets, apart from the live ones
        let runs: Vec<u32> = files
            .iter()
            .flat_map(|f| {
                f.slots
                    .iter()
                    .flat_map(|s| &s.variants)
                    .flat_map(|v| v.runs.iter().map(|r| r.offset))
            })
            .collect();
        assert!(runs.contains(&((base_of("a.bin") + TEX_AT) as u32)));
        assert!(runs.contains(&((base_of("b.bin") + TEX_AT) as u32)));
    }

    /// An asset served as its own file (no container) keeps one base entry with live runs, anchors and samples.
    #[test]
    fn an_ordinary_asset_is_one_base_entry_with_live_runs() {
        struct Plain;
        impl Container for Plain {
            fn wrap(&self, content: &[u8]) -> Result<Vec<u8>, BoxError> {
                Ok(content.to_vec())
            }
            fn runs(&self, at: usize, bytes: &[u8]) -> Vec<(usize, Vec<u8>)> {
                vec![(at, bytes.to_vec())]
            }
        }
        struct Own;
        impl Files for Own {
            fn open(&self, path: &str) -> Result<(Vec<u8>, Box<dyn Container>), BoxError> {
                Ok((member(path), Box::new(Plain)))
            }
            fn also(&self, _: &[(String, i64)]) -> Result<Vec<(String, Vec<u8>)>, BoxError> {
                Ok(Vec::new())
            }
            fn loaded_starts(&self, _: &str, _: &[u8]) -> Vec<u32> {
                vec![0]
            }
            fn texture_size(&self, _: &str, _: &[u8], _: &str) -> Result<(u32, u32), BoxError> {
                Ok((2, 2))
            }
            fn texture_runs(
                &self,
                _: &str,
                _: &[u8],
                _: &str,
                rgba: &[u8],
            ) -> Result<Vec<(usize, Vec<u8>)>, BoxError> {
                Ok(vec![(TEX_AT, rgba.to_vec())])
            }
        }
        let dir = std::env::temp_dir().join(format!("relift-prompts-plain-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let table = Table {
            diagrams: vec![relift_prompts::table::Diagram {
                file: "a.bin".into(),
                family: "xbox".into(),
                textures: [(
                    "tex".to_string(),
                    relift_prompts::table::Picture {
                        image: png_of(&dir, "t.png", 40),
                        recolor: Vec::new(),
                        keep: Vec::new(),
                    },
                )]
                .into(),
                bound: Vec::new(),
            }],
            ..Table::default()
        };
        let ports = relift_input::native_ports("switch").unwrap();
        make(&table, &ports, &Own, &dir).unwrap();
        let files =
            overlay::read(&std::fs::read(dir.join(DIR).join(overlay::FILE)).unwrap()).unwrap();
        let _ = std::fs::remove_dir_all(&dir);
        assert_eq!(files.len(), 1);
        let f = &files[0];
        assert!(f.base && f.path == "a.bin" && f.anchors == vec![0] && !f.samples.is_empty());
        let v = &f.slots[0].variants[0];
        assert_eq!(v.live.len(), 1);
        assert_eq!(
            (v.live[0].offset as usize, v.live[0].bytes.clone()),
            (TEX_AT, vec![40; 16])
        );
        assert_eq!(v.runs, v.live);
    }
}
