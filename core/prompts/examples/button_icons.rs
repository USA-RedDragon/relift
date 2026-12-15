//! Draws a family's button glyphs, anti-aliased, as RGBA PNGs `<out>/<family>/<control>.<input>.png` for a
//! game's key icon textures. The default layout is a two-channel texture's (as 52x70 BC5 key icons): the first
//! channel 0 on the glyph's symbol and 255 elsewhere, outside the glyph too, so filtering at its edge brings in no
//! dark fringe; alpha the silhouette's coverage. `--ink` writes the ink's coverage in every channel, for one-channel
//! icons (as 32x32 BC4):
//!
//! ```sh
//! cargo run -p relift-prompts --example button_icons -- <out dir> [<width> <height>] [--ink] \
//!     [--font <otf or ttf> --style <style.toml>]
//! ```
//!
//! With `--font` and `--style` the buttons the game's icons show are drawn as the game draws them
//! (`relift_prompts::icon`): the style file holds the game icons' measurements in pixels, the font gives the
//! letters (normally the game's own, from the player's dump); every other input is Kenney's glyph. Without them
//! every glyph is Kenney's, its ink fit in a square one pixel inside the texture's width and centred. A style file:
//!
//! ```toml
//! width = 52.0
//! height = 70.0
//! disc = 50.0
//! letter = { cap = 25.25, stem = 6.0, most = 30.0 }
//! pair = { cap = 23.3, stem = 4.56, most = 36.0 }
//! symbol = { span = 23.5, stroke = 5.62 }
//! bumper = { width = 49.1, height = 42.9, outer = 14.5, inner = 0.0 }
//! trigger = { width = 47.9, height = 42.9, outer = 21.75, inner = 11.75 }
//! ```

use std::path::{Path, PathBuf};

use relift_prompts::art::{Family, Input};
use relift_prompts::font::FontOutlines;
use relift_prompts::icon::{self, Label, Style, Symbol, Tab};
use relift_prompts::kenney;
use relift_prompts::outline::{Outline, pt};

const CONTROLS: [&str; 10] = ["a", "b", "x", "y", "l", "r", "zl", "zr", "plus", "minus"];

type Res<T> = Result<T, Box<dyn std::error::Error>>;

fn kenney_fit(family: Family, input: Input, (w, h): (usize, usize)) -> Option<Outline> {
    let o = kenney::draw(family, &[(input, None)])?;
    let b = o.ink_bounds()?;
    let side = w as f32 - 2.0;
    let s = side / b.width().max(b.height());
    let (cx, cy) = ((b.x0 + b.x1) / 2.0, (b.y0 + b.y1) / 2.0);
    Some(o.map(|p| {
        pt(
            (p.x - cx) * s + w as f32 / 2.0,
            (p.y - cy) * s + h as f32 / 2.0,
        )
    }))
}

fn raster(o: &Outline, (w, h): (usize, usize), ink: bool) -> Vec<u8> {
    let body = o.coverage(w, h);
    if ink {
        return body.iter().flat_map(|&v| [v, v, v, 255]).collect();
    }
    let shape = o.silhouette().coverage(w, h);
    body.iter()
        .zip(&shape)
        .flat_map(|(&k, &a)| {
            let v = 255 - a.saturating_sub(k);
            [v, v, v, a]
        })
        .collect()
}

fn write(path: &Path, rgba: &[u8], (w, h): (usize, usize)) -> Res<()> {
    let mut bytes = Vec::new();
    let mut enc = png::Encoder::new(&mut bytes, w as u32, h as u32);
    enc.set_color(png::ColorType::Rgba);
    enc.set_depth(png::BitDepth::Eight);
    enc.write_header()?.write_image_data(rgba)?;
    relift_cache::write_if_changed(path, &bytes)?;
    Ok(())
}

fn num(t: &toml::Table, k: &str) -> Res<f32> {
    match t.get(k) {
        Some(toml::Value::Float(v)) => Ok(*v as f32),
        Some(toml::Value::Integer(v)) => Ok(*v as f32),
        _ => Err(format!("style: no number `{k}`").into()),
    }
}

fn part<'a>(t: &'a toml::Table, k: &str) -> Res<&'a toml::Table> {
    t.get(k)
        .and_then(toml::Value::as_table)
        .ok_or_else(|| format!("style: no table `{k}`").into())
}

fn read_style(path: &Path) -> Res<Style> {
    let t: toml::Table = std::fs::read_to_string(path)?.parse()?;
    let label = |k: &str| -> Res<Label> {
        let p = part(&t, k)?;
        Ok(Label {
            cap: num(p, "cap")?,
            stem: num(p, "stem")?,
            most: num(p, "most")?,
        })
    };
    let tab = |k: &str| -> Res<Tab> {
        let p = part(&t, k)?;
        Ok(Tab {
            width: num(p, "width")?,
            height: num(p, "height")?,
            outer: num(p, "outer")?,
            inner: num(p, "inner")?,
        })
    };
    let sy = part(&t, "symbol")?;
    Ok(Style {
        width: num(&t, "width")?,
        height: num(&t, "height")?,
        disc: num(&t, "disc")?,
        letter: label("letter")?,
        pair: label("pair")?,
        symbol: Symbol {
            span: num(sy, "span")?,
            stroke: num(sy, "stroke")?,
        },
        bumper: tab("bumper")?,
        trigger: tab("trigger")?,
    })
}

fn main() -> Res<()> {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let usage =
        "usage: button_icons <out dir> [<width> <height>] [--ink] [--font <file> --style <file>]";
    let out = PathBuf::from(args.first().ok_or(usage)?);
    let after = |flag: &str| {
        args.iter()
            .position(|a| a == flag)
            .and_then(|i| args.get(i + 1))
            .map(PathBuf::from)
    };
    let ink = args.iter().any(|a| a == "--ink");
    let (font, style) = (after("--font"), after("--style"));
    let dims: Vec<usize> = args
        .iter()
        .skip(1)
        .take_while(|a| !a.starts_with("--"))
        .filter_map(|a| a.parse().ok())
        .collect();
    let size = match dims[..] {
        [w, h] => (w, h),
        _ => (52, 70),
    };
    let game = match (font, style) {
        (Some(f), Some(s)) => Some((FontOutlines::read(&std::fs::read(f)?)?, read_style(&s)?)),
        (None, None) => None,
        _ => return Err(usage.into()),
    };
    for family in Family::ALL {
        if !family.is_pad() || family == Family::Switch {
            continue;
        }
        let dir = out.join(family.name());
        std::fs::create_dir_all(&dir)?;
        for n in relift_input::host_names()
            .iter()
            .filter(|n| n.device == relift_input::Device::Gamepad && !n.axis)
        {
            let Ok(v) = u16::try_from(n.value) else {
                continue;
            };
            let input = Input::Button(v);
            let drawn = game
                .as_ref()
                .and_then(|(letters, style)| icon::draw(family, input, letters, style))
                .or_else(|| kenney_fit(family, input, size));
            let Some(o) = drawn else {
                continue;
            };
            let rgba = raster(&o, size, ink);
            for c in CONTROLS {
                write(&dir.join(format!("{c}.{}.png", n.name)), &rgba, size)?;
            }
        }
    }
    Ok(())
}
