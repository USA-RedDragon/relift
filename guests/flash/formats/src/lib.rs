//! The Flash SWF format as relift reads it: [`parse`] decompresses a movie
//! with Ruffle's `swf` crate and walks its tags, root timeline and sprites,
//! into the code units relift lifts: AVM1 action blocks with the place that
//! owns them, and ABC files for AVM2. It also lists what a movie may load at
//! run time (embedded SWFs in binary data, imported movies), and [`census`]
//! counts the features that bring in code the file does not hold.

pub mod census;

use std::fmt;

/// Why a movie was refused.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Error {
    /// What is wrong.
    pub message: String,
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(&self.message)
    }
}

impl std::error::Error for Error {}

impl From<swf::error::Error> for Error {
    fn from(e: swf::error::Error) -> Error {
        Error {
            message: e.to_string(),
        }
    }
}

/// How the movie body after the 8-byte header is stored.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Compression {
    /// `FWS`: stored.
    None,
    /// `CWS`: zlib.
    Zlib,
    /// `ZWS`: LZMA.
    Lzma,
}

/// The movie's header and file attributes.
#[derive(Clone, Debug, PartialEq)]
pub struct Header {
    /// The SWF version byte.
    pub version: u8,
    /// The body's compression.
    pub compression: Compression,
    /// Frames per second.
    pub frame_rate: f64,
    /// Stage width in pixels.
    pub width: f64,
    /// Stage height in pixels.
    pub height: f64,
    /// Frames on the root timeline.
    pub num_frames: u16,
    /// The movie runs ActionScript 3 (AVM2) instead of AVM1.
    pub as3: bool,
    /// The length the header gives for the uncompressed movie.
    pub uncompressed_len: u32,
}

/// The place that owns an AVM1 action block. `sprite` is `None` on the root
/// timeline; frames count from 0.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Owner {
    /// A `DoAction` tag, run when its frame is reached.
    Frame {
        /// The sprite whose timeline holds it.
        sprite: Option<u16>,
        /// The frame.
        frame: u16,
    },
    /// A `DoInitAction` tag, run once before the sprite's first instance.
    Init {
        /// The sprite it initializes.
        sprite: u16,
    },
    /// An `onClipEvent` or `on` handler of a placed clip.
    ClipEvent {
        /// The sprite whose timeline places the clip.
        sprite: Option<u16>,
        /// The frame of the `PlaceObject`.
        frame: u16,
        /// The clip's depth.
        depth: u16,
        /// The event flags the handler runs for.
        events: u32,
    },
    /// A `DefineButton` or `DefineButton2` action.
    Button {
        /// The button's character id.
        button: u16,
        /// The condition bits (all ones for a `DefineButton` action).
        conditions: u16,
    },
}

/// One AVM1 action block.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ActionBlock {
    /// Where it is attached.
    pub owner: Owner,
    /// The action records.
    pub code: Vec<u8>,
}

/// One ABC file from a `DoAbc` or `DoAbc2` tag.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct AbcUnit {
    /// The `DoAbc2` name, empty for `DoAbc`.
    pub name: String,
    /// The `DoAbc2` lazy-initialize flag.
    pub lazy: bool,
    /// The sprite whose timeline holds it, `None` on the root timeline.
    pub sprite: Option<u16>,
    /// The frame it runs on.
    pub frame: u16,
    /// The ABC bytes.
    pub data: Vec<u8>,
}

/// One `DefineBinaryData` character.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct BinaryData {
    /// The character id.
    pub id: u16,
    /// Its bytes.
    pub data: Vec<u8>,
}

impl BinaryData {
    /// The compression of the SWF this data holds, if it is one.
    pub fn embedded_swf(&self) -> Option<Compression> {
        signature(&self.data)
    }
}

/// An `ImportAssets` or `ImportAssets2` tag: characters taken from another
/// movie at load time.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Import {
    /// The movie's URL as written.
    pub url: String,
    /// The local ids and the exported names they bind.
    pub assets: Vec<(u16, String)>,
}

/// A parsed movie.
#[derive(Clone, Debug, PartialEq)]
pub struct Movie {
    /// The header.
    pub header: Header,
    /// The ABC files in tag order.
    pub abc: Vec<AbcUnit>,
    /// The AVM1 action blocks in tag order.
    pub actions: Vec<ActionBlock>,
    /// The binary data characters.
    pub binary: Vec<BinaryData>,
    /// The imports.
    pub imports: Vec<Import>,
    /// The `ExportAssets` names.
    pub exports: Vec<(u16, String)>,
    /// The `SymbolClass` links (id 0 is the document class).
    pub symbol_classes: Vec<(u16, String)>,
    /// Tags skipped because they do not parse, as the player skips them:
    /// the tag code and the reason.
    pub damaged: Vec<(u16, String)>,
    /// A timeline ended inside a tag (its declared length runs past the
    /// data), where the player stops reading that timeline.
    pub truncated: bool,
}

/// The compression of a SWF, read from its signature, or `None` when the
/// bytes do not start like one (signature, a version from 1 to 64, and a
/// length of at least the header).
pub fn signature(bytes: &[u8]) -> Option<Compression> {
    if bytes.len() < 8 {
        return None;
    }
    let compression = match &bytes[..3] {
        b"FWS" => Compression::None,
        b"CWS" => Compression::Zlib,
        b"ZWS" => Compression::Lzma,
        _ => return None,
    };
    let version = bytes[3];
    let len = u32::from_le_bytes([bytes[4], bytes[5], bytes[6], bytes[7]]);
    ((1..=64).contains(&version) && len >= 8).then_some(compression)
}

/// Decompresses and walks a movie. The walk reads tags as Flash Player
/// and Ruffle do: a timeline ends at an `End` tag or at the end of its
/// data, a tag whose length runs past the data ends it too
/// ([`Movie::truncated`]), and a tag that does not parse is skipped
/// ([`Movie::damaged`]).
pub fn parse(bytes: &[u8]) -> Result<Movie, Error> {
    let buf = swf::decompress_swf(bytes)?;
    let h = &buf.header;
    let encoding = swf::SwfStr::encoding_for_version(h.version());
    let stage = h.stage_size();
    let header = Header {
        version: h.version(),
        compression: match h.compression() {
            swf::Compression::None => Compression::None,
            swf::Compression::Zlib => Compression::Zlib,
            swf::Compression::Lzma => Compression::Lzma,
        },
        frame_rate: h.frame_rate().to_f64(),
        width: (stage.x_max - stage.x_min).to_pixels(),
        height: (stage.y_max - stage.y_min).to_pixels(),
        num_frames: h.num_frames(),
        as3: h.is_action_script_3(),
        uncompressed_len: h.uncompressed_len().max(0) as u32,
    };
    let mut movie = Movie {
        header,
        abc: Vec::new(),
        actions: Vec::new(),
        binary: Vec::new(),
        imports: Vec::new(),
        exports: Vec::new(),
        symbol_classes: Vec::new(),
        damaged: Vec::new(),
        truncated: false,
    };
    walk(&mut movie, &buf.data, h.version(), None, encoding);
    Ok(movie)
}

const DEFINE_SPRITE: u16 = 39;

enum Read<'a> {
    Tag(swf::Tag<'a>),
    Sprite(&'a [u8]),
    Damaged(String),
}

fn tags<'a>(movie: &mut Movie, data: &'a [u8], version: u8) -> Vec<(u16, Read<'a>)> {
    let mut out = Vec::new();
    let mut rest = data;
    while !rest.is_empty() {
        let mut reader = swf::read::Reader::new(rest, version);
        let Ok((code, len)) = reader.read_tag_code_and_length() else {
            movie.truncated = true;
            break;
        };
        let head = rest.len() - reader.get_ref().len();
        if len > reader.get_ref().len() {
            movie.truncated = true;
            break;
        }
        let whole = &rest[..head + len];
        rest = &rest[head + len..];
        if code == 0 {
            break;
        }
        if code == DEFINE_SPRITE {
            out.push((code, Read::Sprite(&whole[head..])));
            continue;
        }
        let tag = match swf::read::Reader::new(whole, version).read_tag() {
            Ok(t) => Read::Tag(t),
            Err(e) => Read::Damaged(e.to_string()),
        };
        out.push((code, tag));
    }
    out
}

fn text(s: &swf::SwfStr, encoding: &'static swf::Encoding) -> String {
    s.to_string_lossy(encoding)
}

fn walk(
    movie: &mut Movie,
    data: &[u8],
    version: u8,
    sprite: Option<u16>,
    encoding: &'static swf::Encoding,
) {
    let mut frame: u16 = 0;
    for (code, tag) in tags(movie, data, version) {
        let tag = match tag {
            Read::Damaged(reason) => {
                movie.damaged.push((code, reason));
                continue;
            }
            Read::Sprite(body) => {
                if body.len() < 4 {
                    movie
                        .damaged
                        .push((code, "sprite header runs past the tag".into()));
                    continue;
                }
                let id = u16::from_le_bytes([body[0], body[1]]);
                walk(movie, &body[4..], version, Some(id), encoding);
                continue;
            }
            Read::Tag(t) => t,
        };
        let tag = &tag;
        match tag {
            swf::Tag::ShowFrame => frame = frame.saturating_add(1),
            swf::Tag::DoAction(code) => movie.actions.push(ActionBlock {
                owner: Owner::Frame { sprite, frame },
                code: code.to_vec(),
            }),
            swf::Tag::DoInitAction { id, action_data } => movie.actions.push(ActionBlock {
                owner: Owner::Init { sprite: *id },
                code: action_data.to_vec(),
            }),
            swf::Tag::PlaceObject(place) => {
                if let Some(clip) = &place.clip_actions {
                    for record in &clip.records {
                        movie.actions.push(ActionBlock {
                            owner: Owner::ClipEvent {
                                sprite,
                                frame,
                                depth: place.depth,
                                events: record.events.bits(),
                            },
                            code: record.action_data.to_vec(),
                        });
                    }
                }
            }
            swf::Tag::DefineButton(button) | swf::Tag::DefineButton2(button) => {
                for action in &button.actions {
                    movie.actions.push(ActionBlock {
                        owner: Owner::Button {
                            button: button.id,
                            conditions: action.conditions.bits(),
                        },
                        code: action.action_data.to_vec(),
                    });
                }
            }
            swf::Tag::DoAbc(data) => movie.abc.push(AbcUnit {
                name: String::new(),
                lazy: false,
                sprite,
                frame,
                data: data.to_vec(),
            }),
            swf::Tag::DoAbc2(abc) => movie.abc.push(AbcUnit {
                name: text(abc.name, encoding),
                lazy: abc.flags.contains(swf::DoAbc2Flag::LAZY_INITIALIZE),
                sprite,
                frame,
                data: abc.data.to_vec(),
            }),
            swf::Tag::DefineBinaryData(bin) => movie.binary.push(BinaryData {
                id: bin.id,
                data: bin.data.to_vec(),
            }),
            swf::Tag::ImportAssets { url, imports } | swf::Tag::ImportAssets2 { url, imports } => {
                movie.imports.push(Import {
                    url: text(url, encoding),
                    assets: imports
                        .iter()
                        .map(|a| (a.id, text(a.name, encoding)))
                        .collect(),
                })
            }
            swf::Tag::ExportAssets(assets) => movie
                .exports
                .extend(assets.iter().map(|a| (a.id, text(a.name, encoding)))),
            swf::Tag::SymbolClass(links) => movie
                .symbol_classes
                .extend(links.iter().map(|l| (l.id, text(l.class_name, encoding)))),
            _ => {}
        }
    }
}
