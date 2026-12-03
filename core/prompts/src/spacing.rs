//! A row of button icons spaced for wide drawings (`[[prompts.spacing]]`,
//! [`crate::table::Spacing`]): one overlay slot per icon but the last, its
//! variants float deltas ([`crate::overlay::Slot::add`]) that move the icons
//! before it and the row's text left by the room its drawing needs.

use crate::build::Advance;
use crate::overlay::{OWN, Run, Slot, Variant};
use crate::table::Spacing;

/// The room (layout units) a drawing of `advance` font units needs past `fits`, at `scale` layout units per font
/// unit, rounded.
pub fn room(advance: u16, fits: f32, scale: f32) -> f32 {
    ((f32::from(advance) - fits).max(0.0) * scale).round()
}

/// The slots for `s` over `content`, given each drawing's advance by (code, family, inputs) as the font build made
/// them. An icon's variants are the drawings that need room, plus, for a family whose own drawing needs room, its
/// other drawings with none (so an exact match never falls back to the family's own).
pub fn slots(s: &Spacing, content: &[u8], advances: &[Advance]) -> Result<Vec<Slot>, String> {
    let n = s.icons.len();
    for &(at, _) in &s.xs {
        if at as usize + 4 > content.len() {
            return Err(format!("an x at {at:#x} lies past the file"));
        }
    }
    let mut out = Vec::new();
    for (j, (control, code)) in s.icons.iter().enumerate().take(n - 1) {
        let moved: Vec<u32> =
            s.xs.iter()
                .filter(|&&(_, slot)| slot <= j || slot == n)
                .map(|&(at, _)| at)
                .collect();
        let mine: Vec<&Advance> = advances.iter().filter(|a| a.0 == *code).collect();
        if mine.is_empty() {
            return Err(format!("{code:04X} is not a button code of the fonts"));
        }
        let wide_own: Vec<u8> = mine
            .iter()
            .filter(|a| a.2.is_empty() && room(a.3, s.fits, s.scale) > 0.0)
            .map(|a| a.1)
            .collect();
        let mut variants = Vec::new();
        for a in &mine {
            let r = room(a.3, s.fits, s.scale);
            if r == 0.0 && !wide_own.contains(&a.1) {
                continue;
            }
            let runs: Vec<Run> = if r == 0.0 {
                Vec::new()
            } else {
                moved
                    .iter()
                    .map(|&at| Run {
                        offset: at,
                        bytes: (-r).to_le_bytes().to_vec(),
                    })
                    .collect()
            };
            variants.push(Variant {
                family: a.1,
                inputs: a.2.clone(),
                code: 0,
                live: runs.clone(),
                runs,
            });
        }
        if variants.is_empty() {
            continue;
        }
        variants.push(Variant {
            family: OWN,
            inputs: Vec::new(),
            code: 0,
            runs: Vec::new(),
            live: moved
                .iter()
                .map(|&at| Run {
                    offset: at,
                    bytes: content[at as usize..at as usize + 4].to_vec(),
                })
                .collect(),
        });
        out.push(Slot {
            port: s.port.clone(),
            controls: vec![(control.clone(), 0)],
            code: 0,
            own: 0,
            add: true,
            variants,
        });
    }
    Ok(out)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn row() -> Spacing {
        Spacing {
            file: "f".into(),
            port: "p1".into(),
            fits: 720.0,
            scale: 0.1,
            icons: vec![
                ("l".into(), 0xE044),
                ("r".into(), 0xE045),
                ("a".into(), 0xE040),
            ],
            xs: vec![(0, 0), (4, 1), (8, 2), (12, 3)],
        }
    }

    #[test]
    fn room_is_the_excess_past_fits_scaled_and_rounded() {
        assert_eq!(room(1030, 720.0, 0.1), 31.0);
        assert_eq!(room(700, 720.0, 0.1), 0.0);
    }

    #[test]
    fn a_wide_icon_moves_the_icons_before_it_and_the_text() {
        let content = vec![0u8; 16];
        let lb = vec![(1u8, 0i8, 9u16)];
        let adv = vec![
            (0xE045, 1, lb.clone(), 1030),
            (0xE045, 1, vec![(1, 0, 1)], 600),
            (0xE044, 1, vec![(1, 0, 1)], 600),
            (0xE040, 1, lb.clone(), 1030),
        ];
        let s = slots(&row(), &content, &adv).expect("slots");
        assert_eq!(s.len(), 1, "l needs no room anywhere; the last icon stays");
        assert_eq!(s[0].controls, [("r".to_string(), 0)]);
        assert!(s[0].add);
        let v = &s[0].variants[0];
        assert_eq!(v.inputs, lb);
        let at: Vec<u32> = v.runs.iter().map(|r| r.offset).collect();
        assert_eq!(at, [0, 4, 12], "icons 0 and 1 and the text");
        assert_eq!(v.runs[0].bytes, (-31.0f32).to_le_bytes());
        assert_eq!(s[0].variants.last().map(|v| v.family), Some(OWN));
    }
}
