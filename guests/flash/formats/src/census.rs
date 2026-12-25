//! Counts what a movie holds as code and which features can bring in code
//! the file does not hold, so a lift can say up front what it covers.
//!
//! AVM1 and AVM2 have no source eval: every function a movie runs is either
//! in its action blocks and ABC files or in another SWF it loads. The census
//! looks for those loads: `Loader`, `loadBytes` and definition lookups in
//! the ABC string pools; `loadMovie`, `loadMovieNum`, `MovieClipLoader` and
//! `_level` targets in AVM1; `ImportAssets`; and SWFs embedded as binary
//! data.

use crate::Movie;

/// The features found, each true when the movie uses it somewhere.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Uses {
    /// An ABC names `flash.display.Loader`.
    pub loader: bool,
    /// An ABC names `loadBytes`.
    pub load_bytes: bool,
    /// An ABC names `getDefinitionByName` or `getDefinition`.
    pub definition_by_name: bool,
    /// AVM1 `loadMovie` into a clip (`GetUrl2` with a sprite target) or by name.
    pub avm1_load_movie: bool,
    /// AVM1 `loadMovieNum` (`GetUrl` to a `_level` target, or a `_level` string).
    pub avm1_load_movie_num: bool,
    /// AVM1 `MovieClipLoader` or `loadClip`.
    pub avm1_movie_clip_loader: bool,
}

/// Where the code a movie runs comes from.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum Reach {
    /// Only from the file itself.
    Closed,
    /// Also from SWFs embedded as binary data, found at import.
    Embedded,
    /// Also from other files it loads or imports by name.
    External,
    /// `loadBytes` with no embedded SWF to account for it: bytes made at run
    /// time, which only a capture run finds.
    Generated,
}

/// The census of one movie.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Census {
    /// ABC files.
    pub abc_units: usize,
    /// ABC files the reader refuses.
    pub abc_unreadable: usize,
    /// Method bodies over all readable ABC files.
    pub method_bodies: usize,
    /// Bytecode bytes in those bodies.
    pub abc_code_bytes: usize,
    /// AVM1 action blocks.
    pub avm1_blocks: usize,
    /// Action records, function bodies included.
    pub avm1_actions: usize,
    /// Action bytes over all blocks.
    pub avm1_code_bytes: usize,
    /// Blocks with a record the reader cannot decode.
    pub avm1_unreadable: usize,
    /// Records with an opcode the reader does not know.
    pub avm1_unknown: usize,
    /// Binary data characters holding a SWF.
    pub embedded_swfs: usize,
    /// `ImportAssets` tags.
    pub imports: usize,
    /// The features found.
    pub uses: Uses,
}

impl Census {
    /// Where the movie's code comes from.
    pub fn reach(&self) -> Reach {
        let u = &self.uses;
        if u.load_bytes && self.embedded_swfs == 0 {
            Reach::Generated
        } else if (u.loader && !u.load_bytes)
            || u.avm1_load_movie
            || u.avm1_load_movie_num
            || u.avm1_movie_clip_loader
            || self.imports > 0
        {
            Reach::External
        } else if self.embedded_swfs > 0 {
            Reach::Embedded
        } else {
            Reach::Closed
        }
    }
}

/// Takes the census of a parsed movie.
pub fn census(movie: &Movie) -> Census {
    let mut c = Census {
        abc_units: movie.abc.len(),
        avm1_blocks: movie.actions.len(),
        embedded_swfs: movie
            .binary
            .iter()
            .filter(|b| b.embedded_swf().is_some())
            .count(),
        imports: movie.imports.len(),
        ..Census::default()
    };
    for unit in &movie.abc {
        abc(&mut c, &unit.data);
    }
    for block in &movie.actions {
        c.avm1_code_bytes += block.code.len();
        if !avm1(&mut c, &block.code) {
            c.avm1_unreadable += 1;
        }
    }
    c
}

fn abc(c: &mut Census, data: &[u8]) {
    let Ok(file) = swf::avm2::read::Reader::new(data).read() else {
        c.abc_unreadable += 1;
        return;
    };
    c.method_bodies += file.method_bodies.len();
    c.abc_code_bytes += file
        .method_bodies
        .iter()
        .map(|b| b.code.len())
        .sum::<usize>();
    for s in &file.constant_pool.strings {
        match s.as_slice() {
            b"Loader" => c.uses.loader = true,
            b"loadBytes" => c.uses.load_bytes = true,
            b"getDefinitionByName" | b"getDefinition" => c.uses.definition_by_name = true,
            _ => {}
        }
    }
}

fn avm1_string(c: &mut Census, s: &[u8]) {
    match s {
        b"loadMovie" => c.uses.avm1_load_movie = true,
        b"loadMovieNum" => c.uses.avm1_load_movie_num = true,
        b"MovieClipLoader" | b"loadClip" => c.uses.avm1_movie_clip_loader = true,
        _ if s.starts_with(b"_level") => c.uses.avm1_load_movie_num = true,
        _ => {}
    }
}

fn avm1(c: &mut Census, code: &[u8]) -> bool {
    use swf::avm1::types::{Action, Value};
    let mut reader = swf::avm1::read::Reader::new(code);
    let mut ok = true;
    while !reader.get_ref().is_empty() {
        let action = match reader.read_action() {
            Ok(a) => a,
            Err(_) => return false,
        };
        c.avm1_actions += 1;
        match action {
            Action::End => break,
            Action::ConstantPool(pool) => {
                for s in pool {
                    match s {
                        Ok(s) => avm1_string(c, s.as_bytes()),
                        Err(_) => return false,
                    }
                }
            }
            Action::Push(values) => {
                for v in values {
                    match v {
                        Ok(Value::Str(s)) => avm1_string(c, s.as_bytes()),
                        Ok(_) => {}
                        Err(_) => return false,
                    }
                }
            }
            Action::GetUrl(get) => {
                if get.target.as_bytes().starts_with(b"_level") {
                    c.uses.avm1_load_movie_num = true;
                }
            }
            Action::GetUrl2(get) => {
                if get.is_target_sprite() && !get.is_load_vars() {
                    c.uses.avm1_load_movie = true;
                }
            }
            Action::DefineFunction(f) => ok &= avm1(c, f.actions),
            Action::DefineFunction2(f) => ok &= avm1(c, f.actions),
            Action::With(w) => ok &= avm1(c, w.actions),
            Action::Try(t) => {
                ok &= avm1(c, t.try_body);
                if let Some((_, body)) = t.catch_body {
                    ok &= avm1(c, body);
                }
                if let Some(body) = t.finally_body {
                    ok &= avm1(c, body);
                }
            }
            Action::Unknown(_) => c.avm1_unknown += 1,
            _ => {}
        }
    }
    ok
}
