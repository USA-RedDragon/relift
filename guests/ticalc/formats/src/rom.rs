//! ROM dump model detection: size first, then evidence in the first bytes.

use crate::error::{Error, Result};
use crate::model::{Family, Model};

/// Where the model came from.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Source {
    /// The size names one model.
    Size,
    /// Evidence in the bytes picked the family.
    Evidence,
    /// Chosen by the user.
    Override,
}

impl Source {
    /// A short name for tool output.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Source::Size => "size",
            Source::Evidence => "evidence",
            Source::Override => "override",
        }
    }
}

/// A ROM dump and the model it is judged to come from.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Rom {
    /// The image length.
    pub len: usize,
    /// The model.
    pub model: Model,
    /// Where the model came from.
    pub source: Source,
    /// Whether another model fits as well.
    pub ambiguous: bool,
    /// The other models that fit.
    pub alternatives: Vec<Model>,
    /// Why.
    pub reasons: Vec<String>,
}

const KIB: usize = 1024;

/// coverage: ticalc/formats rom.size.256k rom.size.512k rom.size.1m rom.size.2m rom.size.4m
fn by_size(len: usize) -> Option<&'static [Model]> {
    match len {
        n if n == 256 * KIB => Some(&[Model::Ti83]),
        n if n == 512 * KIB => Some(&[Model::Ti83p]),
        n if n == 1024 * KIB => Some(&[Model::Ti84p]),
        n if n == 2048 * KIB => Some(&[Model::Ti84pse, Model::Ti83pse, Model::Ti89, Model::Ti92p]),
        n if n == 4096 * KIB => Some(&[Model::Ti84pce, Model::Ti89t, Model::V200]),
        _ => None,
    }
}

fn looks_z80(rom: &[u8]) -> bool {
    matches!(rom.first(), Some(0xF3 | 0xC3 | 0x18))
}

fn looks_68k(rom: &[u8]) -> bool {
    let word = |at: usize| {
        rom.get(at..at + 4)
            .map(|b| u32::from_be_bytes([b[0], b[1], b[2], b[3]]))
    };
    match (word(0), word(4)) {
        (Some(sp), Some(pc)) => {
            sp % 2 == 0 && pc % 2 == 0 && sp < 0x0100_0000 && pc < 0x0100_0000 && pc != 0
        }
        _ => false,
    }
}

impl Rom {
    /// Judge an image. `model` overrides the detection.
    ///
    /// # Errors
    ///
    /// The image is empty or of a size no model has, the model name is
    /// unknown, or the override does not take this size.
    pub fn parse(image: &[u8], model: Option<&str>) -> Result<Rom> {
        if image.is_empty() {
            return Err(Error::Empty);
        }
        let len = image.len();
        let fits = by_size(len).ok_or(Error::UnknownSize(len))?;
        let mut reasons = vec![format!("{} KiB image", len / KIB)];
        if let Some(name) = model {
            let m = Model::from_name(name).ok_or_else(|| Error::UnknownModel(name.to_owned()))?;
            if !fits.contains(&m) {
                return Err(Error::SizeMismatch {
                    model: name.to_owned(),
                    len,
                });
            }
            reasons.push(format!("model {} given explicitly", m.name()));
            return Ok(Rom {
                len,
                model: m,
                source: Source::Override,
                ambiguous: false,
                alternatives: Vec::new(),
                reasons,
            });
        }
        let mut cands: Vec<Model> = fits.to_vec();
        let mut source = Source::Size;
        if cands.len() > 1 {
            let (z, m) = (looks_z80(image), looks_68k(image));
            let want = match (z, m) {
                (true, false) => Some(Family::Z80),
                (false, true) => Some(Family::M68k),
                _ => None,
            };
            reasons.push(format!(
                "first bytes: Z80 reset code {}, 68k vector table {}",
                if z { "yes" } else { "no" },
                if m { "yes" } else { "no" }
            ));
            if let Some(f) = want {
                let kept: Vec<Model> = cands.iter().copied().filter(|c| c.family() == f).collect();
                if !kept.is_empty() {
                    cands = kept;
                    source = Source::Evidence;
                    reasons.push(format!("evidence picks the {} family", f.name()));
                }
            }
        }
        let model = cands[0];
        let alternatives = cands[1..].to_vec();
        let ambiguous = !alternatives.is_empty();
        if ambiguous {
            reasons.push("the size and bytes do not tell these models apart".into());
        }
        Ok(Rom {
            len,
            model,
            source,
            ambiguous,
            alternatives,
            reasons,
        })
    }
}
