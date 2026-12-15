//! The `[prompts]` table of `relift.toml`: which of the game's files show
//! buttons, and where.
//!
//! ```toml
//! [prompts]
//! label_font = "Font2/Scalable/ClarimoUDPE-DemiBold.Nin_Ounce_NVN2.bfotf.zs"
//!
//! [[prompts.font]]
//! file = "Font2/Scalable/External.Nin_Ounce_NVN2.bfotf.zs"
//!
//! [prompts.font.codes]
//! E040 = "a"
//! E05E = "lstick_y+ lstick_x- lstick_y- lstick_x+"
//! ```
//!
//! A file inside a container the game's file system holds (an engine's resource archive relift does not read) is
//! named `<file>#<member>`, and the project supplies the unwrap and rewrap step: `container = ["<program>", "<arg>"...]`
//! in `[prompts.switch]` names a host program run at build time as `<command> unwrap <romfs> <file> <member> <out>`
//! (writes the member's content) and `<command> wrap <romfs> <file> <member> <content> <out>` (writes
//! `<file>.rlsplice`, the replacement of the whole file as pieces of the original and new bytes, which the runtime
//! serves from a tree layer). Both print `{"content_at": n}`: content byte i is byte n + i of the replacement; `wrap` may add `"also": {"<path>": "<file>"}` for other files of the RomFS to serve (a size table kept in a second file).
//! A splice file is `"RLSPLICE"`, u32 1, u32 pieces, u64 total size, then per piece u32 kind (0 the file below, 1
//! own bytes), u32 0, u64 offset, u64 length, then the own bytes after the table.
//!
//! To draw the icons rather than supply PNG files, give the measurements in a project style file
//! (see `examples/button_icons.rs`) and map each texture name to a control. `ink` puts the whole drawing
//! in the first channel (BC4); `mask` puts the button value in the first and its silhouette in alpha
//! (BC5). The style size must match the texture. The Switch family keeps the game's own icons.
//!
//! ```toml
//! [prompts]
//! label_font = "ui.pack#bold.otf"
//! [prompts.switch]
//! container = ["./tools/container"]
//! [[prompts.icons]]
//! file = "ui.pack#hud"
//! style = "buttons.toml"
//! channels = "mask"
//! textures = { Accept = "a", Cancel = "b", Menu = "p2.plus" }
//! ```
//!
//! `box_fit = <n>` (optional) draws a gamepad's buttons into each game
//! glyph's box, a square around its centre, up to n times as wide
//! (`build::fit_box`); without it a drawing takes the game glyph's height.
//!
//! Paths are inside the game's own file system (a Switch RomFS, a DS
//! NitroFS, a Linux guest's tree). `label_font` is the game font relift's
//! drawn glyphs take their letters from. Each `[[prompts.font]]` is a font
//! whose glyphs at the listed code points (hex) are buttons: the value names
//! the controls the glyph stands for, space separated, each
//! `[<port>.]<control>[+|-]` (port `p1` when left out; `+`/`-` one half of an
//! axis control). Several controls draw together: the keys that move
//! something as on a keyboard, a stick's ways as arrows. A guest may read
//! settings of its own from `[prompts.<guest>]` (the file containers it
//! knows), which this table keeps as they are. A code given as a table,
//! `{ controls = "<controls>", families = ["keyboard"] }`, is drawn only for
//! the families listed; the others show the game's own glyph there.
//!
//! A `[[prompts.diagram]]` puts a family's own pictures in a texture archive
//! of the game (a controller picture with lines to its controls), shown
//! while that family's prompts are: each texture named in `textures` takes
//! an image of the project (a PNG of the texture's size), a plain path or a
//! table with `image` and either rule below. The guest encodes them in the
//! textures' own formats.
//!
//! ```toml
//! [[prompts.diagram]]
//! file = "UI/Common.bntx.zs"
//! family = "xbox"
//! # textures that show the input bound to a control: one picture per gamepad input ({input}: its name); with
//! # over, drawn over the plain picture and written only where some picture changes it
//! bound = [
//!     { texture = "LetterA", control = "a", images = "faces/xbox/bound/letter.{input}.png" },
//!     { texture = "Lines", control = "a", images = "faces/xbox/bound/lines.a.{input}.png", over = true },
//! ]
//! [prompts.diagram.textures]
//! Pad = "faces/xbox/Pad.png"
//! # each grey of the image (its RGB mean) takes the colour given for it, between two given greys the blend
//! PadTinted = { image = "faces/xbox/Pad.png", recolor = { "51" = "#100c08", "100" = "#5a4a30" } }
//! # the game's own texture kept inside these boxes (x0, y0, x1, y1), the image the lighter over it
//! Lines = { image = "faces/xbox/Lines.png", keep = [[0, 0, 147, 1511]] }
//! ```
//!
//! A `[[prompts.places]]` moves parts of a layout to where the gamepad inputs
//! bound to some controls are (a ring of buttons whose places follow a
//! rebind). `places` names the pad input at each place, control i's own
//! place being place i. Each control goes to the place of its bound input,
//! unless an earlier control took it; one bound elsewhere (or not to a pad)
//! to its own place when free, else to the first free one. `moves` gives,
//! for a control at a place, what to write in each copy of the layout
//! (`copies`: each `start` in the file that holds `holds` before the next
//! one), at offsets in the copy: bytes copied from elsewhere in it, or
//! 32-bit floats. `expect` checks the copy is the layout known (the parts
//! stay as the game has them when it is not). Keyboards keep the own places.
//!
//! ```toml
//! [[prompts.places]]
//! file = "UI/Layouts.blarc.zs"
//! copies = { start = "BFFH", holds = "Ring\u0000RootPane" }
//! controls = ["a", "b"]
//! places = ["east", "south"]
//! expect = [{ at = 0x100, f32 = [320.0, 320.0] }]
//! [prompts.places.moves]
//! "a.south" = [{ to = 0x204, from = 0x304, len = 8 }, { to = 0x220, f32 = [0.0, -80.0] }]
//! ```
//!
//! A `[[prompts.spacing]]` makes room in a layout for wide buttons: a row of
//! button icons (`icons`: each one's control and the font code its text
//! shows it with) laid out from the left, each a fixed step apart. An icon
//! whose drawing's advance is past `fits` font units moves the icons before
//! it and the row's text left by the excess times `scale` (layout units per
//! font unit, rounded); the last icon stays. `xs` names the floats (an x) of
//! each icon's panes and of the text's (slot = the number of icons), as
//! offsets of the file's content.
//!
//! ```toml
//! [[prompts.spacing]]
//! file = "UI/Layouts.blarc.zs"
//! fits = 720
//! scale = 0.1
//! icons = [["l", "E044"], ["a", "E040"]]
//! xs = [[0x1000, 0], [0x1044, 1], [0x0ff0, 2]]
//! ```

use std::collections::BTreeMap;
use std::fmt;

use crate::art::Way;

/// A control a prompt stands for.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct SlotControl {
    /// The port id.
    pub port: String,
    /// The control id.
    pub control: String,
    /// 1 or -1 for one half of an axis control, 0 for the whole control.
    pub half: i8,
}

impl SlotControl {
    /// The way the control moves something: a half of a control whose id ends in `_x` or `_y`, or a control whose id
    /// ends in `up`, `down`, `left` or `right` (a d-pad's).
    pub fn way(&self) -> Option<Way> {
        let last = self.control.rsplit('_').next();
        match (last, self.half) {
            (Some("x"), 1) | (Some("right"), 0) => Some(Way::Right),
            (Some("x"), -1) | (Some("left"), 0) => Some(Way::Left),
            (Some("y"), 1) | (Some("up"), 0) => Some(Way::Up),
            (Some("y"), -1) | (Some("down"), 0) => Some(Way::Down),
            _ => None,
        }
    }

    fn parse(text: &str) -> Result<SlotControl, Error> {
        let (body, half) = if let Some(b) = text.strip_suffix('+') {
            (b, 1)
        } else if let Some(b) = text.strip_suffix('-') {
            (b, -1)
        } else {
            (text, 0)
        };
        let (port, control) = body.split_once('.').unwrap_or(("p1", body));
        let ok =
            |s: &str| !s.is_empty() && s.chars().all(|c| c.is_ascii_alphanumeric() || c == '_');
        if !ok(port) || !ok(control) {
            return Err(Error(format!("`{text}` is not [<port>.]<control>[+|-]")));
        }
        Ok(SlotControl {
            port: port.into(),
            control: control.into(),
            half,
        })
    }
}

/// A font whose glyphs at some code points are buttons.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct FontEntry {
    /// The file, in the game's file system.
    pub file: String,
    /// Each button code point and the controls it stands for.
    pub codes: BTreeMap<u32, Vec<SlotControl>>,
    /// The codes drawn only for some families (`crate::art::Family::name`); the others keep the game's glyph.
    pub families: BTreeMap<u32, Vec<String>>,
}

/// The `[prompts]` table.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct Table {
    /// The game font the drawn glyphs' letters come from.
    pub label_font: Option<String>,
    /// Gamepad drawings fitted to the game glyph's box, up to this many times as wide.
    pub box_fit: Option<f32>,
    /// The fonts with button glyphs.
    pub fonts: Vec<FontEntry>,
    /// `[prompts.<guest>]` tables, for the guest's own settings.
    pub guest: BTreeMap<String, toml::Table>,
    /// The families' own pictures.
    pub diagrams: Vec<Diagram>,
    /// Drawn button textures, grouped by archive and style.
    pub icons: Vec<Icons>,
    /// Layout parts that follow the controls' inputs.
    pub places: Vec<Places>,
    /// Rows of icons spaced for wide buttons.
    pub spacing: Vec<Spacing>,
}

/// A row of button icons in a layout, spaced for wide drawings.
#[derive(Clone, Debug, PartialEq)]
pub struct Spacing {
    /// The file, in the game's file system.
    pub file: String,
    /// The port of the controls.
    pub port: String,
    /// The advance (font units) an icon takes with no room made.
    pub fits: f32,
    /// Layout units per font unit past `fits`.
    pub scale: f32,
    /// Each icon's control and its font code, left to right.
    pub icons: Vec<(String, u32)>,
    /// Each float x of the row: its content offset and slot (an icon's index, or the number of icons for the text).
    pub xs: Vec<(u32, usize)>,
}

/// One write of a [`Places`] move, at an offset of a layout copy.
#[derive(Clone, Debug, PartialEq)]
pub enum Write {
    /// `len` bytes copied from `from` of the same copy.
    Copy { to: u32, from: u32, len: u32 },
    /// Little-endian 32-bit floats.
    Floats { to: u32, values: Vec<f32> },
}

/// Parts of a layout placed where the inputs bound to some controls are.
#[derive(Clone, Debug, PartialEq)]
pub struct Places {
    /// The file, in the game's file system.
    pub file: String,
    /// The bytes each copy of the layout starts with.
    pub start: Vec<u8>,
    /// Bytes a copy holds before the next start.
    pub holds: Vec<u8>,
    /// The port of the controls.
    pub port: String,
    /// The controls; control i's own place is place i.
    pub controls: Vec<String>,
    /// The gamepad input (relift input name) at each place.
    pub places: Vec<String>,
    /// Values a copy has when it is the layout known.
    pub expect: Vec<Write>,
    /// For (control, place): what to write in each copy.
    pub moves: BTreeMap<(usize, usize), Vec<Write>>,
}

/// A family's own pictures in a texture archive of the game.
#[derive(Clone, Debug, PartialEq)]
pub struct Diagram {
    /// The archive, in the game's file system.
    pub file: String,
    /// The family (`crate::art::Family::name`).
    pub family: String,
    /// Each texture's picture.
    pub textures: BTreeMap<String, Picture>,
    /// Textures whose picture follows the input bound to a control.
    pub bound: Vec<Bound>,
}

/// A texture showing the input bound to a control: one picture per gamepad input.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Bound {
    /// The texture.
    pub texture: String,
    /// The port of the control.
    pub port: String,
    /// The control.
    pub control: String,
    /// The pictures' path, `{input}` standing for each gamepad input's name.
    pub images: String,
    /// Each picture is drawn over the texture's plain picture (`textures`, required), the lighter of the two, and only
    /// the blocks some picture changes are written (several controls' lines on one texture); the family's own is the
    /// picture of the control's default input. Otherwise each picture is the whole texture, and an input without a
    /// file keeps the plain picture, else the game's own.
    pub over: bool,
}

/// The picture a texture takes.
#[derive(Clone, Debug, PartialEq)]
pub struct Picture {
    /// The image, a path in the project.
    pub image: String,
    /// Greys (0..255) and the colour each takes; empty for the image as it is.
    pub recolor: Vec<(u8, [u8; 3])>,
    /// Boxes (x0, y0, x1, y1) of the game's own texture kept under the image.
    pub keep: Vec<[u32; 4]>,
}

/// A `[prompts]` table that is not as described in the module docs.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Error(pub String);

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "[prompts]: {}", self.0)
    }
}

impl std::error::Error for Error {}

impl Table {
    /// The `[prompts]` table of a parsed `relift.toml`; None when it has none.
    ///
    /// # Errors
    ///
    /// A key has the wrong type, a code is not hex, or a control is malformed.
    pub fn from_manifest(doc: &toml::Table) -> Result<Option<Table>, Error> {
        let Some(v) = doc.get("prompts") else {
            return Ok(None);
        };
        let t = v.as_table().ok_or_else(|| Error("is not a table".into()))?;
        let mut out = Table::default();
        for (k, v) in t {
            match (k.as_str(), v) {
                ("label_font", toml::Value::String(s)) => out.label_font = Some(s.clone()),
                ("box_fit", v @ (toml::Value::Float(_) | toml::Value::Integer(_))) => {
                    let w = v
                        .as_float()
                        .or_else(|| v.as_integer().map(|i| i as f64))
                        .unwrap_or(0.0);
                    if w.is_nan() || w < 1.0 {
                        return Err(Error("box_fit is under 1".into()));
                    }
                    out.box_fit = Some(w as f32);
                }
                ("font", toml::Value::Array(a)) => {
                    for f in a {
                        out.fonts.push(font_entry(f)?);
                    }
                }
                ("icons", toml::Value::Array(a)) => {
                    for entry in a {
                        out.icons.push(icons(entry)?);
                    }
                }
                ("diagram", toml::Value::Array(a)) => {
                    for d in a {
                        out.diagrams.push(diagram(d)?);
                    }
                }
                ("spacing", toml::Value::Array(a)) => {
                    for p in a {
                        out.spacing.push(spacing(p)?);
                    }
                }
                ("places", toml::Value::Array(a)) => {
                    for p in a {
                        out.places.push(places(p)?);
                    }
                }
                (_, toml::Value::Table(g)) => {
                    out.guest.insert(k.clone(), g.clone());
                }
                _ => return Err(Error(format!("`{k}` is not a key of [prompts]"))),
            }
        }
        Ok(Some(out))
    }
}

fn font_entry(v: &toml::Value) -> Result<FontEntry, Error> {
    let t = v
        .as_table()
        .ok_or_else(|| Error("prompts.font holds a non-table".into()))?;
    let file = t
        .get("file")
        .and_then(toml::Value::as_str)
        .ok_or_else(|| Error("prompts.font needs file = \"<path>\"".into()))?
        .to_string();
    let mut codes = BTreeMap::new();
    let mut families = BTreeMap::new();
    let c = t
        .get("codes")
        .and_then(toml::Value::as_table)
        .ok_or_else(|| Error(format!("prompts.font {file}: needs a codes table")))?;
    for (k, v) in c {
        let code = u32::from_str_radix(k.trim_start_matches("U+"), 16).map_err(|_| {
            Error(format!(
                "prompts.font {file}: `{k}` is not a hex code point"
            ))
        })?;
        let bad = |what: &str| Error(format!("prompts.font {file}: {k} {what}"));
        let s = match v {
            toml::Value::String(s) => s.as_str(),
            toml::Value::Table(e) => {
                for key in e.keys() {
                    if key != "controls" && key != "families" {
                        return Err(bad(&format!("has `{key}`, not a key of a code")));
                    }
                }
                if let Some(f) = e.get("families") {
                    let names: Vec<String> = f
                        .as_array()
                        .ok_or_else(|| bad("families is not a list"))?
                        .iter()
                        .map(|n| {
                            n.as_str()
                                .filter(|n| crate::art::Family::ALL.iter().any(|f| f.name() == *n))
                                .map(str::to_string)
                                .ok_or_else(|| bad(&format!("families: {n} is not a family")))
                        })
                        .collect::<Result<_, _>>()?;
                    families.insert(code, names);
                }
                e.get("controls")
                    .and_then(toml::Value::as_str)
                    .ok_or_else(|| bad("needs controls = \"<controls>\""))?
            }
            _ => return Err(bad("is not a string or a table")),
        };
        let controls = s
            .split_whitespace()
            .map(SlotControl::parse)
            .collect::<Result<Vec<_>, _>>()?;
        if controls.is_empty() {
            return Err(Error(format!("prompts.font {file}: {k} names no control")));
        }
        codes.insert(code, controls);
    }
    for k in t.keys() {
        if k != "file" && k != "codes" {
            return Err(Error(format!(
                "prompts.font {file}: `{k}` is not a key of it"
            )));
        }
    }
    Ok(FontEntry {
        file,
        codes,
        families,
    })
}

/// A set of buttons in one texture archive, drawn with the label font.
#[derive(Clone, Debug, PartialEq)]
pub struct Icons {
    /// The file in the guest file system.
    pub file: String,
    /// Project file with the pixel measurements of the buttons.
    pub style: String,
    /// Single-channel ink instead of value and silhouette.
    pub ink: bool,
    /// The control shown by each texture.
    pub textures: BTreeMap<String, SlotControl>,
}

fn icons(v: &toml::Value) -> Result<Icons, Error> {
    let bad = |s: &str| Error(format!("prompts.icons: {s}"));
    let t = v.as_table().ok_or_else(|| bad("expected a table"))?;
    for k in t.keys() {
        if !matches!(k.as_str(), "file" | "style" | "channels" | "textures") {
            return Err(bad(&format!("unexpected key `{k}`")));
        }
    }
    let text = |k| {
        t.get(k)
            .and_then(toml::Value::as_str)
            .filter(|s| !s.is_empty())
            .ok_or_else(|| bad(&format!("needs {k}")))
    };
    let ink = match text("channels")? {
        "ink" => true,
        "mask" => false,
        _ => return Err(bad("channels must be ink or mask")),
    };
    let mut textures = BTreeMap::new();
    for (name, c) in t
        .get("textures")
        .and_then(toml::Value::as_table)
        .filter(|m| !m.is_empty())
        .ok_or_else(|| bad("needs textures"))?
    {
        let control =
            SlotControl::parse(c.as_str().ok_or_else(|| bad("expected a control name"))?)?;
        if control.half != 0 || name.is_empty() {
            return Err(bad("expected a named button texture and a whole control"));
        }
        textures.insert(name.clone(), control);
    }
    Ok(Icons {
        file: text("file")?.into(),
        style: text("style")?.into(),
        ink,
        textures,
    })
}

fn diagram(v: &toml::Value) -> Result<Diagram, Error> {
    let t = v
        .as_table()
        .ok_or_else(|| Error("prompts.diagram holds a non-table".into()))?;
    let s = |k: &str| t.get(k).and_then(toml::Value::as_str).map(str::to_string);
    let file = s("file").ok_or_else(|| Error("prompts.diagram needs file = \"<path>\"".into()))?;
    let family = s("family").ok_or_else(|| {
        Error(format!(
            "prompts.diagram {file}: needs family = \"<family>\""
        ))
    })?;
    if !crate::art::Family::ALL.iter().any(|f| f.name() == family) {
        return Err(Error(format!(
            "prompts.diagram {file}: `{family}` is not a family"
        )));
    }
    let mut textures = BTreeMap::new();
    let tx = t
        .get("textures")
        .and_then(toml::Value::as_table)
        .ok_or_else(|| Error(format!("prompts.diagram {file}: needs a textures table")))?;
    for (name, v) in tx {
        let bad = |what: &str| Error(format!("prompts.diagram {file}: {name}: {what}"));
        let pic = match v {
            toml::Value::String(image) => Picture {
                image: image.clone(),
                recolor: Vec::new(),
                keep: Vec::new(),
            },
            toml::Value::Table(p) => {
                let image = p
                    .get("image")
                    .and_then(toml::Value::as_str)
                    .ok_or_else(|| bad("needs image = \"<path>\""))?
                    .to_string();
                let mut recolor = Vec::new();
                if let Some(r) = p.get("recolor") {
                    let r = r.as_table().ok_or_else(|| bad("recolor is not a table"))?;
                    for (grey, colour) in r {
                        let g: u8 = grey
                            .parse()
                            .map_err(|_| bad("a recolor grey is not 0..255"))?;
                        let c = colour
                            .as_str()
                            .and_then(|c| c.strip_prefix('#'))
                            .filter(|c| c.len() == 6)
                            .and_then(|c| u32::from_str_radix(c, 16).ok())
                            .ok_or_else(|| bad("a recolor colour is not \"#rrggbb\""))?;
                        recolor.push((g, [(c >> 16) as u8, (c >> 8) as u8, c as u8]));
                    }
                    recolor.sort_by_key(|e| e.0);
                }
                let mut keep = Vec::new();
                if let Some(k) = p.get("keep") {
                    for b in k.as_array().ok_or_else(|| bad("keep is not a list"))? {
                        let n: Vec<u32> = b
                            .as_array()
                            .map(|a| {
                                a.iter()
                                    .filter_map(|v| v.as_integer())
                                    .filter_map(|v| u32::try_from(v).ok())
                                    .collect()
                            })
                            .unwrap_or_default();
                        let [x0, y0, x1, y1] = n[..] else {
                            return Err(bad("a keep box is not [x0, y0, x1, y1]"));
                        };
                        keep.push([x0, y0, x1, y1]);
                    }
                }
                for k in p.keys() {
                    if !matches!(k.as_str(), "image" | "recolor" | "keep") {
                        return Err(bad(&format!("`{k}` is not a key of it")));
                    }
                }
                Picture {
                    image,
                    recolor,
                    keep,
                }
            }
            _ => return Err(bad("is not a path or a table")),
        };
        textures.insert(name.clone(), pic);
    }
    let mut bound = Vec::new();
    if let Some(b) = t.get("bound") {
        let b = b
            .as_array()
            .ok_or_else(|| Error(format!("prompts.diagram {file}: bound is not a list")))?;
        for v in b {
            let bad = |what: &str| Error(format!("prompts.diagram {file}: bound: {what}"));
            let e = v.as_table().ok_or_else(|| bad("holds a non-table"))?;
            let s = |k: &str| e.get(k).and_then(toml::Value::as_str).map(str::to_string);
            let texture = s("texture").ok_or_else(|| bad("needs texture = \"<name>\""))?;
            let control = s("control").ok_or_else(|| bad("needs control = \"<control>\""))?;
            let images = s("images")
                .filter(|i| i.contains("{input}"))
                .ok_or_else(|| bad("needs images = \"<path with {input}>\""))?;
            let over = match e.get("over") {
                None => false,
                Some(toml::Value::Boolean(o)) => *o,
                Some(_) => return Err(bad("over is not true or false")),
            };
            if over && !textures.contains_key(&texture) {
                return Err(bad(&format!(
                    "{texture} is drawn over its plain picture, and has none"
                )));
            }
            for k in e.keys() {
                if !matches!(
                    k.as_str(),
                    "texture" | "control" | "images" | "port" | "over"
                ) {
                    return Err(bad(&format!("`{k}` is not a key of it")));
                }
            }
            bound.push(Bound {
                texture,
                port: s("port").unwrap_or_else(|| "p1".into()),
                control,
                images,
                over,
            });
        }
    }
    for k in t.keys() {
        if !matches!(k.as_str(), "file" | "family" | "textures" | "bound") {
            return Err(Error(format!(
                "prompts.diagram {file}: `{k}` is not a key of it"
            )));
        }
    }
    Ok(Diagram {
        file,
        family,
        textures,
        bound,
    })
}

fn write_of(v: &toml::Value, bad: &dyn Fn(&str) -> Error, key: &str) -> Result<Write, Error> {
    let t = v.as_table().ok_or_else(|| bad("a write is not a table"))?;
    let n = |k: &str| {
        t.get(k)
            .and_then(toml::Value::as_integer)
            .and_then(|v| u32::try_from(v).ok())
    };
    let to = n(key).ok_or_else(|| bad(&format!("a write needs {key} = <offset>")))?;
    if let Some(f) = t.get("f32") {
        let values = f
            .as_array()
            .ok_or_else(|| bad("f32 is not a list"))?
            .iter()
            .map(|v| {
                v.as_float()
                    .or_else(|| v.as_integer().map(|i| i as f64))
                    .map(|v| v as f32)
                    .ok_or_else(|| bad("an f32 value is not a number"))
            })
            .collect::<Result<_, _>>()?;
        return Ok(Write::Floats { to, values });
    }
    match (n("from"), n("len")) {
        (Some(from), Some(len)) => Ok(Write::Copy { to, from, len }),
        _ => Err(bad("a write needs from and len, or f32")),
    }
}

fn spacing(v: &toml::Value) -> Result<Spacing, Error> {
    let t = v
        .as_table()
        .ok_or_else(|| Error("prompts.spacing holds a non-table".into()))?;
    let file = t
        .get("file")
        .and_then(toml::Value::as_str)
        .ok_or_else(|| Error("prompts.spacing needs file = \"<path>\"".into()))?
        .to_string();
    let bad = |what: &str| Error(format!("prompts.spacing {file}: {what}"));
    let num = |k: &str| {
        t.get(k)
            .and_then(|v| v.as_float().or_else(|| v.as_integer().map(|i| i as f64)))
            .map(|v| v as f32)
            .ok_or_else(|| bad(&format!("needs {k} = <number>")))
    };
    let (fits, scale) = (num("fits")?, num("scale")?);
    let mut icons = Vec::new();
    for i in t
        .get("icons")
        .and_then(toml::Value::as_array)
        .ok_or_else(|| bad("needs icons = [[control, code], ...]"))?
    {
        let pair = i.as_array().map(|a| (a.first(), a.get(1), a.len()));
        let Some((Some(c), Some(code), 2)) = pair else {
            return Err(bad("an icon is not [control, code]"));
        };
        let code = code
            .as_str()
            .and_then(|s| u32::from_str_radix(s.trim_start_matches("U+"), 16).ok())
            .ok_or_else(|| bad("an icon's code is not hex"))?;
        let c = c
            .as_str()
            .ok_or_else(|| bad("an icon's control is not a string"))?;
        icons.push((c.to_string(), code));
    }
    if icons.len() < 2 {
        return Err(bad("needs two icons or more"));
    }
    let mut xs = Vec::new();
    for x in t
        .get("xs")
        .and_then(toml::Value::as_array)
        .ok_or_else(|| bad("needs xs = [[offset, slot], ...]"))?
    {
        let n: Vec<i64> = x
            .as_array()
            .map(|a| a.iter().filter_map(toml::Value::as_integer).collect())
            .unwrap_or_default();
        let [at, slot] = n[..] else {
            return Err(bad("an x is not [offset, slot]"));
        };
        let at = u32::try_from(at).map_err(|_| bad("an x's offset is not a u32"))?;
        let slot = usize::try_from(slot)
            .ok()
            .filter(|s| *s <= icons.len())
            .ok_or_else(|| bad("an x's slot is past the text's"))?;
        xs.push((at, slot));
    }
    for k in t.keys() {
        if !matches!(
            k.as_str(),
            "file" | "port" | "fits" | "scale" | "icons" | "xs"
        ) {
            return Err(bad(&format!("`{k}` is not a key of it")));
        }
    }
    let port = t
        .get("port")
        .and_then(toml::Value::as_str)
        .unwrap_or("p1")
        .to_string();
    Ok(Spacing {
        file,
        port,
        fits,
        scale,
        icons,
        xs,
    })
}

fn places(v: &toml::Value) -> Result<Places, Error> {
    let t = v
        .as_table()
        .ok_or_else(|| Error("prompts.places holds a non-table".into()))?;
    let file = t
        .get("file")
        .and_then(toml::Value::as_str)
        .ok_or_else(|| Error("prompts.places needs file = \"<path>\"".into()))?
        .to_string();
    let bad = |what: &str| Error(format!("prompts.places {file}: {what}"));
    let strings = |k: &str| -> Result<Vec<String>, Error> {
        t.get(k)
            .and_then(toml::Value::as_array)
            .ok_or_else(|| bad(&format!("needs {k} = [...]")))?
            .iter()
            .map(|s| {
                s.as_str()
                    .map(str::to_string)
                    .ok_or_else(|| bad(&format!("{k} holds a non-string")))
            })
            .collect()
    };
    let controls = strings("controls")?;
    let places = strings("places")?;
    if controls.len() != places.len() || controls.is_empty() {
        return Err(bad("needs as many places as controls"));
    }
    let copies = t
        .get("copies")
        .and_then(toml::Value::as_table)
        .ok_or_else(|| bad("needs copies = { start, holds }"))?;
    let text = |k: &str| {
        copies
            .get(k)
            .and_then(toml::Value::as_str)
            .map(|s| s.as_bytes().to_vec())
            .filter(|s| !s.is_empty())
            .ok_or_else(|| bad(&format!("copies needs {k}")))
    };
    let (start, holds) = (text("start")?, text("holds")?);
    let mut expect = Vec::new();
    for e in t
        .get("expect")
        .map(|e| e.as_array().ok_or_else(|| bad("expect is not a list")))
        .transpose()?
        .into_iter()
        .flatten()
    {
        expect.push(write_of(e, &bad, "at")?);
    }
    let mut moves = BTreeMap::new();
    let m = t
        .get("moves")
        .and_then(toml::Value::as_table)
        .ok_or_else(|| bad("needs a moves table"))?;
    for (k, v) in m {
        let (c, p) = k
            .split_once('.')
            .and_then(|(c, p)| {
                Some((
                    controls.iter().position(|x| x == c)?,
                    places.iter().position(|x| x == p)?,
                ))
            })
            .ok_or_else(|| bad(&format!("moves: `{k}` is not <control>.<place>")))?;
        let writes = v
            .as_array()
            .ok_or_else(|| bad(&format!("moves: {k} is not a list")))?
            .iter()
            .map(|w| write_of(w, &bad, "to"))
            .collect::<Result<_, _>>()?;
        moves.insert((c, p), writes);
    }
    for k in t.keys() {
        if !matches!(
            k.as_str(),
            "file" | "port" | "copies" | "controls" | "places" | "expect" | "moves"
        ) {
            return Err(bad(&format!("`{k}` is not a key of it")));
        }
    }
    let port = t
        .get("port")
        .and_then(toml::Value::as_str)
        .unwrap_or("p1")
        .to_string();
    Ok(Places {
        file,
        start,
        holds,
        port,
        controls,
        places,
        expect,
        moves,
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn reads_fonts_codes_controls_and_guest_tables() {
        let doc: toml::Table = toml::from_str(
            r#"
            [prompts]
            label_font = "Font/Label.otf"
            box_fit = 1.6
            [[prompts.font]]
            file = "Font/Icons.otf"
            [prompts.font.codes]
            E040 = "a"
            E05E = "lstick_y+ p2.lstick_x-"
            [prompts.switch]
            size_table = "x"
            "#,
        )
        .expect("toml");
        let t = Table::from_manifest(&doc).expect("table").expect("some");
        assert_eq!(t.label_font.as_deref(), Some("Font/Label.otf"));
        assert_eq!(t.box_fit, Some(1.6));
        let f = &t.fonts[0];
        assert_eq!(f.codes[&0xE040][0].control, "a");
        let s = &f.codes[&0xE05E];
        assert_eq!(
            (s[0].way(), s[1].port.as_str(), s[1].way()),
            (Some(Way::Up), "p2", Some(Way::Left))
        );
        assert!(t.guest.contains_key("switch"));
    }

    #[test]
    fn icons_are_drawn_from_a_style_without_picture_files() {
        let doc = r#"
            [prompts]
            label_font = "ui.bin#bold.otf"
            [[prompts.icons]]
            file = "ui.bin#buttons"
            style = "buttons.toml"
            channels = "mask"
            [prompts.icons.textures]
            Accept = "a"
            Back = "p2.b"
        "#;
        let parse = |s: &str| Table::from_manifest(&s.parse().unwrap());
        assert!(parse(doc).is_ok());
        for bad in [
            doc.replace("mask", "alpha"),
            doc.replace("p2.b", ""),
            doc.replace("style =", "typo ="),
        ] {
            assert!(parse(&bad).is_err());
        }
    }

    #[test]
    fn reads_a_diagram_with_plain_recolored_and_kept_pictures() {
        let doc: toml::Table = toml::from_str(
            r##"
            [[prompts.diagram]]
            file = "UI/Common.bntx"
            family = "xbox"
            bound = [
                { texture = "LetterA", control = "a", images = "faces/LetterA.{input}.png" },
                { texture = "Lines", control = "zl", images = "faces/l.{input}.png", over = true },
            ]
            [prompts.diagram.textures]
            Pad = "faces/Pad.png"
            Tint = { image = "faces/Pad.png", recolor = { "100" = "#5a4a30", "51" = "#100c08" } }
            Lines = { image = "faces/Lines.png", keep = [[0, 0, 147, 1511]] }
            "##,
        )
        .expect("toml");
        let t = Table::from_manifest(&doc).expect("table").expect("some");
        let d = &t.diagrams[0];
        assert_eq!(
            (d.file.as_str(), d.family.as_str()),
            ("UI/Common.bntx", "xbox")
        );
        assert_eq!(d.textures["Pad"].image, "faces/Pad.png");
        assert_eq!(
            d.textures["Tint"].recolor,
            [(51, [0x10, 0x0c, 0x08]), (100, [0x5a, 0x4a, 0x30])]
        );
        assert_eq!(d.textures["Lines"].keep, [[0, 0, 147, 1511]]);
        assert_eq!(
            (
                d.bound[0].texture.as_str(),
                d.bound[0].control.as_str(),
                d.bound[0].over
            ),
            ("LetterA", "a", false)
        );
        assert!(d.bound[1].over);
        let bad: toml::Table = toml::from_str(
            "[[prompts.diagram]]\nfile = \"f\"\nfamily = \"gamecube\"\ntextures = {}",
        )
        .expect("toml");
        assert!(Table::from_manifest(&bad).is_err());
    }

    #[test]
    fn a_code_drawn_for_some_families_only() {
        let doc: toml::Table = toml::from_str(
            r#"
            [[prompts.font]]
            file = "f"
            [prompts.font.codes]
            E040 = "a"
            E05E = { controls = "lstick_y+ lstick_x-", families = ["keyboard"] }
            "#,
        )
        .expect("toml");
        let t = Table::from_manifest(&doc).expect("table").expect("some");
        let f = &t.fonts[0];
        assert_eq!(f.codes[&0xE05E].len(), 2);
        assert_eq!(f.families[&0xE05E], ["keyboard"]);
        assert!(!f.families.contains_key(&0xE040));
        for bad in [
            "E05E = { controls = \"a\", families = [\"gamecube\"] }",
            "E05E = { families = [\"xbox\"] }",
            "E05E = { controls = \"a\", only = 1 }",
        ] {
            let doc: toml::Table = toml::from_str(&format!(
                "[[prompts.font]]\nfile = \"f\"\n[prompts.font.codes]\n{bad}"
            ))
            .expect("toml");
            assert!(Table::from_manifest(&doc).is_err(), "{bad}");
        }
    }

    #[test]
    fn reads_places_with_copies_expectations_and_moves() {
        let doc: toml::Table = toml::from_str(
            r#"
            [[prompts.places]]
            file = "UI/L.blarc"
            copies = { start = "BFFH", holds = "Ring" }
            controls = ["a", "b"]
            places = ["east", "south"]
            expect = [{ at = 0x100, f32 = [320.0, 320] }]
            [prompts.places.moves]
            "a.south" = [{ to = 4, from = 8, len = 2 }, { to = 0x20, f32 = [0.0, -80.0] }]
            "#,
        )
        .expect("toml");
        let t = Table::from_manifest(&doc).expect("table").expect("some");
        let p = &t.places[0];
        assert_eq!(
            (p.start.as_slice(), p.holds.as_slice()),
            (&b"BFFH"[..], &b"Ring"[..])
        );
        assert_eq!(
            p.expect,
            [Write::Floats {
                to: 0x100,
                values: vec![320.0, 320.0]
            }]
        );
        assert_eq!(
            p.moves[&(0, 1)],
            [
                Write::Copy {
                    to: 4,
                    from: 8,
                    len: 2
                },
                Write::Floats {
                    to: 0x20,
                    values: vec![0.0, -80.0]
                }
            ]
        );
        for bad in [
            "controls = [\"a\"]\nplaces = [\"east\", \"south\"]",
            "controls = [\"a\"]\nplaces = [\"east\"]\nmoves = { \"a.west\" = [] }",
        ] {
            let doc: toml::Table = toml::from_str(&format!(
                "[[prompts.places]]\nfile = \"f\"\ncopies = {{ start = \"B\", holds = \"R\" }}\n{bad}"
            ))
            .expect("toml");
            assert!(Table::from_manifest(&doc).is_err(), "{bad}");
        }
    }

    #[test]
    fn reads_a_row_spaced_for_wide_icons() {
        let doc: toml::Table = toml::from_str(
            r#"
            [[prompts.spacing]]
            file = "UI/L.blarc"
            fits = 720
            scale = 0.1
            icons = [["l", "E044"], ["a", "E040"]]
            xs = [[0x1000, 0], [0x1044, 1], [0x0ff0, 2]]
            "#,
        )
        .expect("toml");
        let t = Table::from_manifest(&doc).expect("table").expect("some");
        let s = &t.spacing[0];
        assert_eq!(
            s.icons,
            [("l".to_string(), 0xE044), ("a".to_string(), 0xE040)]
        );
        assert_eq!(s.xs, [(0x1000, 0), (0x1044, 1), (0x0ff0, 2)]);
        assert_eq!((s.fits, s.scale), (720.0, 0.1));
        let bad: toml::Table = toml::from_str(
            "[[prompts.spacing]]\nfile = \"f\"\nfits = 1\nscale = 1\nicons = [[\"l\", \"E044\"], [\"a\", \"E040\"]]\nxs = [[4, 3]]",
        )
        .expect("toml");
        assert!(Table::from_manifest(&bad).is_err());
    }

    #[test]
    fn refuses_a_code_that_is_not_hex() {
        let doc: toml::Table =
            toml::from_str("[[prompts.font]]\nfile = \"f\"\n[prompts.font.codes]\nzz = \"a\"")
                .expect("toml");
        assert!(Table::from_manifest(&doc).is_err());
    }
}
