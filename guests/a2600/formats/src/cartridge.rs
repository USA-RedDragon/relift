//! A parsed cartridge image.

use crate::detect;
use crate::error::{Error, Result};
use crate::evidence::Evidence;
use crate::scheme::{Choice, Scheme};

/// The largest image any known scheme reaches.
pub const MAX_LEN: usize = 1 << 20;

/// Where the scheme came from.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Source {
    /// Chosen by the user.
    Override,
    /// Chosen from the size and the evidence.
    Detected,
}

impl Source {
    /// A short name for tool output.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Source::Override => "override",
            Source::Detected => "detected",
        }
    }
}

/// The scheme decision.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Decision {
    /// The scheme.
    pub scheme: Scheme,
    /// Whether the cartridge carries Superchip RAM at `$1000-$10FF`.
    pub superchip: bool,
    /// The number of banks.
    pub banks: usize,
    /// The cartridge RAM in bytes.
    pub ram_bytes: usize,
    /// Where the decision came from.
    pub source: Source,
    /// Whether another scheme fits the image as well as this one.
    pub ambiguous: bool,
    /// Why: each piece of evidence, and each reason for ambiguity.
    pub reasons: Vec<String>,
    /// The other schemes that fit.
    pub alternatives: Vec<Scheme>,
}

/// An image with its scheme decision.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Cartridge {
    /// The image length in bytes.
    pub len: usize,
    /// The scheme decision.
    pub decision: Decision,
    /// The evidence behind it.
    pub evidence: Evidence,
}

impl Cartridge {
    /// Parse an image. `override_scheme` is a scheme name (`f8`, `f6sc`,
    /// `3e`, ...) that replaces detection.
    ///
    /// # Errors
    ///
    /// The image is empty, over 1 MiB, of a size no scheme takes, or the
    /// override does not take the size or is not a scheme.
    pub fn parse(image: &[u8], override_scheme: Option<&str>) -> Result<Cartridge> {
        if image.is_empty() {
            return Err(Error::Empty);
        }
        if image.len() > MAX_LEN {
            return Err(Error::TooLarge(image.len()));
        }
        let evidence = Evidence::scan(image);
        let choice: Option<Choice> = override_scheme.map(Scheme::parse).transpose()?;
        let decision = detect::decide(image, &evidence, choice)?;
        Ok(Cartridge {
            len: image.len(),
            decision,
            evidence,
        })
    }
}
