//! Layout parts placed where the gamepad inputs bound to some controls are
//! (`[[prompts.places]]`, [`crate::table::Places`]): the overlay slot whose
//! variants give, for every way the controls can sit on the places' inputs,
//! the writes that move each control's parts to its place.

use std::collections::BTreeSet;

use relift_input::{Device, host_names};

use crate::art::Input;
use crate::overlay::{ANY, Run, Slot, Variant};
use crate::table::{Places, Write};

/// The most controls a [`Places`] may have (its variants grow as (places + 1) to this power).
pub const MAX_CONTROLS: usize = 6;

/// Each control's place: the place of its input (`Some(place)`) unless an earlier control took it; a control at no
/// place, or one taken, its own place (its index) when free, else the first free one.
pub fn resolve(at: &[Option<usize>]) -> Vec<usize> {
    let n = at.len();
    let mut taken = vec![false; n];
    let mut place: Vec<Option<usize>> = vec![None; n];
    for (c, p) in at.iter().enumerate() {
        if let Some(p) = *p
            && p < n
            && !taken[p]
        {
            place[c] = Some(p);
            taken[p] = true;
        }
    }
    for c in 0..n {
        if place[c].is_some() {
            continue;
        }
        let p = if taken[c] {
            taken.iter().position(|t| !t).unwrap_or(c)
        } else {
            c
        };
        place[c] = Some(p);
        taken[p] = true;
    }
    place.into_iter().map(|p| p.unwrap_or(0)).collect()
}

/// The start of each copy of the layout in `content`: each `start` that holds `holds` before the next one.
pub fn copies(content: &[u8], start: &[u8], holds: &[u8]) -> Vec<usize> {
    let find = |hay: &[u8], needle: &[u8]| hay.windows(needle.len()).position(|w| w == needle);
    let mut starts = Vec::new();
    let mut at = 0;
    while let Some(i) = find(&content[at..], start) {
        starts.push(at + i);
        at += i + start.len();
    }
    let ends: Vec<usize> = starts
        .iter()
        .skip(1)
        .copied()
        .chain([content.len()])
        .collect();
    starts
        .into_iter()
        .zip(ends)
        .filter(|&(a, z)| find(&content[a..z], holds).is_some())
        .map(|(a, _)| a)
        .collect()
}

fn bytes_of(content: &[u8], base: usize, w: &Write) -> Option<(usize, Vec<u8>)> {
    match w {
        Write::Copy { to, from, len } => {
            let from = base + *from as usize;
            let b = content.get(from..from + *len as usize)?.to_vec();
            Some((base + *to as usize, b))
        }
        Write::Floats { to, values } => Some((
            base + *to as usize,
            values.iter().flat_map(|v| v.to_le_bytes()).collect(),
        )),
    }
}

/// The slot for `p` over `content`: one variant (any family) per way the controls' inputs can sit on the places
/// that moves any control, its runs at content offsets (`runs` and `live` alike), and the game's own bytes there as
/// the [`crate::overlay::OWN`] variant. None, with the reason, when the file has no copy of the layout or a copy is
/// not the layout `expect` describes, or a write lies outside the file.
pub fn slot(p: &Places, content: &[u8]) -> Result<Slot, String> {
    let n = p.controls.len();
    if n > MAX_CONTROLS {
        return Err(format!("{} controls, at most {MAX_CONTROLS}", n));
    }
    let inputs: Vec<(u8, i8, u16)> = p
        .places
        .iter()
        .map(|name| {
            host_names()
                .iter()
                .find(|h| h.device == Device::Gamepad && !h.axis && h.name == *name)
                .and_then(|h| u16::try_from(h.value).ok())
                .map(|v| Input::Button(v).wire())
                .ok_or_else(|| format!("{name} is not a gamepad button"))
        })
        .collect::<Result<_, _>>()?;
    let bases = copies(content, &p.start, &p.holds);
    if bases.is_empty() {
        return Err("no copy of the layout in the file".into());
    }
    for &b in &bases {
        for e in &p.expect {
            let (at, want) = bytes_of(content, b, e).ok_or("an expect lies outside the file")?;
            if content.get(at..at + want.len()) != Some(&want[..]) {
                return Err(format!(
                    "the copy at {b:#x} is not the layout known (at {at:#x})"
                ));
            }
        }
    }
    let mut variants = Vec::new();
    let mut touched: BTreeSet<(usize, usize)> = BTreeSet::new();
    let ways = n + 1;
    for k in 0..ways.pow(n as u32) {
        let pick: Vec<Option<usize>> = (0..n)
            .map(|c| {
                let d = k / ways.pow(c as u32) % ways;
                (d < n).then_some(d)
            })
            .collect();
        let place = resolve(&pick);
        if place.iter().enumerate().all(|(c, &q)| c == q) {
            continue;
        }
        let mut runs = Vec::new();
        for (c, &q) in place.iter().enumerate() {
            for w in p.moves.get(&(c, q)).into_iter().flatten() {
                for &b in &bases {
                    let (at, bytes) =
                        bytes_of(content, b, w).ok_or("a move lies outside the file")?;
                    if at + bytes.len() > content.len() {
                        return Err(format!("a move writes past the file at {at:#x}"));
                    }
                    touched.insert((at, bytes.len()));
                    runs.push(Run {
                        offset: at as u32,
                        bytes,
                    });
                }
            }
        }
        variants.push((
            pick.iter().filter(|x| x.is_none()).count(),
            Variant {
                family: 0xff,
                inputs: pick
                    .iter()
                    .map(|x| x.map_or((ANY, 0, 0), |d| inputs[d]))
                    .collect(),
                code: 0,
                live: runs.clone(),
                runs,
            },
        ));
    }
    variants.sort_by_key(|v| v.0);
    let mut variants: Vec<Variant> = variants.into_iter().map(|v| v.1).collect();
    variants.push(Variant {
        family: crate::overlay::OWN,
        inputs: Vec::new(),
        code: 0,
        runs: Vec::new(),
        live: touched
            .into_iter()
            .map(|(at, len)| Run {
                offset: at as u32,
                bytes: content[at..at + len].to_vec(),
            })
            .collect(),
    });
    Ok(Slot {
        port: p.port.clone(),
        controls: p.controls.iter().map(|c| (c.clone(), 0)).collect(),
        code: 0,
        own: 0,
        add: false,
        variants,
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::collections::BTreeMap;

    #[test]
    fn each_control_takes_its_inputs_place_else_its_own_else_the_first_free() {
        assert_eq!(resolve(&[Some(1), Some(0), Some(3), Some(2)]), [1, 0, 3, 2]);
        assert_eq!(resolve(&[None, None, None, None]), [0, 1, 2, 3]);
        assert_eq!(resolve(&[Some(1), Some(1), None, None]), [1, 0, 2, 3]);
        assert_eq!(resolve(&[None, Some(0), None, None]), [1, 0, 2, 3]);
        assert_eq!(resolve(&[Some(3), None, None, None]), [3, 1, 2, 0]);
    }

    #[test]
    fn copies_are_the_starts_holding_the_name() {
        let f = b"BFFHxxRingBFFHyyOtherBFFHzRing";
        assert_eq!(copies(f, b"BFFH", b"Ring"), [0, 21]);
    }

    fn places() -> Places {
        Places {
            file: "f".into(),
            start: b"LY".to_vec(),
            holds: b"Ring".to_vec(),
            port: "p1".into(),
            controls: vec!["a".into(), "b".into()],
            places: vec!["east".into(), "south".into()],
            expect: vec![Write::Copy {
                to: 2,
                from: 2,
                len: 4,
            }],
            moves: BTreeMap::from([
                (
                    (0, 1),
                    vec![Write::Floats {
                        to: 8,
                        values: vec![-1.0],
                    }],
                ),
                (
                    (1, 0),
                    vec![Write::Copy {
                        to: 12,
                        from: 6,
                        len: 2,
                    }],
                ),
            ]),
        }
    }

    #[test]
    fn the_variants_move_the_controls_and_the_most_specific_comes_first() {
        let mut content = b"LYRing".to_vec();
        content.extend_from_slice(&[0xAB, 0xCD, 0, 0, 0, 0, 7, 7, 0, 0]);
        let s = slot(&places(), &content).expect("slot");
        let east = Input::Button(crate::art::button::EAST).wire();
        let south = Input::Button(crate::art::button::SOUTH).wire();
        let swapped = s
            .variants
            .iter()
            .position(|v| v.inputs == [south, east])
            .expect("a on south, b on east");
        let v = &s.variants[swapped];
        assert_eq!(v.runs[0].offset, 8);
        assert_eq!(v.runs[0].bytes, (-1.0f32).to_le_bytes());
        assert_eq!(
            (v.runs[1].offset, v.runs[1].bytes.as_slice()),
            (12, &[0xAB, 0xCD][..])
        );
        let loose = s
            .variants
            .iter()
            .position(|v| v.inputs == [south, (ANY, 0, 0)])
            .expect("a on south, b anywhere: b takes the free place");
        assert!(swapped < loose);
        assert!(
            !s.variants.iter().any(|v| v.inputs == [east, (ANY, 0, 0)]),
            "own places: the game's bytes"
        );
        let own = s.variants.last().expect("own");
        assert_eq!(own.family, crate::overlay::OWN);
        assert_eq!(own.live.len(), 2);
        assert_eq!(own.live[0].bytes, content[8..12]);
    }

    #[test]
    fn a_file_without_the_layout_is_refused() {
        let content = b"LYRinX".to_vec();
        assert!(slot(&places(), &content).is_err());
    }
}
