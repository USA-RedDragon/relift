//! The region field at `$1F0`, in its old and new styles.

/// How the three bytes are written.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum RegionStyle {
    /// Letters `J`, `U` and `E` in any order, padded with spaces.
    Old,
    /// One hexadecimal digit whose bits are the regions.
    New,
    /// Spaces or zeros.
    Blank,
    /// Neither style.
    Unknown,
}

/// A video and region combination a cartridge can run as.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum VideoRegion {
    /// Overseas, 60 Hz: North America, Brazil.
    Americas,
    /// Domestic, 60 Hz: Japan, South Korea, Taiwan.
    Japan,
    /// Overseas, 50 Hz: Europe, Hong Kong.
    Europe,
    /// Domestic, 50 Hz: no console was sold with it.
    JapanPal,
}

impl VideoRegion {
    /// A short lowercase name, stable for tool output.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            VideoRegion::Americas => "americas",
            VideoRegion::Japan => "japan",
            VideoRegion::Europe => "europe",
            VideoRegion::JapanPal => "japan-pal",
        }
    }

    /// Whether the console runs at 50 Hz.
    #[must_use]
    pub fn pal(self) -> bool {
        matches!(self, VideoRegion::Europe | VideoRegion::JapanPal)
    }

    /// Whether the console is a domestic (Japanese-market) one.
    #[must_use]
    pub fn domestic(self) -> bool {
        matches!(self, VideoRegion::Japan | VideoRegion::JapanPal)
    }
}

/// The decoded region field.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct RegionField {
    /// The three bytes as written.
    pub raw: [u8; 3],
    /// The style they are in.
    pub style: RegionStyle,
    /// Domestic, 60 Hz.
    pub japan: bool,
    /// Domestic, 50 Hz.
    pub japan_pal: bool,
    /// Overseas, 60 Hz.
    pub americas: bool,
    /// Overseas, 50 Hz.
    pub europe: bool,
}

impl RegionField {
    /// Decode the three bytes. A letter `J`, `U` or `E` makes every byte
    /// read as an old-style letter (a lone `E` is Europe, as the new style's
    /// `E` is never found). Otherwise a single hexadecimal digit padded with
    /// spaces is the new style.
    #[must_use]
    pub fn parse(b: &[u8]) -> RegionField {
        let raw = [b[0], b[1], b[2]];
        let mut f = RegionField {
            raw,
            style: RegionStyle::Unknown,
            japan: false,
            japan_pal: false,
            americas: false,
            europe: false,
        };
        let blank = |c: u8| c == b' ' || c == 0;
        if raw.iter().all(|&c| blank(c)) {
            f.style = RegionStyle::Blank;
            return f;
        }
        if raw
            .iter()
            .all(|&c| matches!(c, b'J' | b'U' | b'E') || blank(c))
        {
            f.style = RegionStyle::Old;
            f.japan = raw.contains(&b'J');
            f.americas = raw.contains(&b'U');
            f.europe = raw.contains(&b'E');
            return f;
        }
        let digits: Vec<u8> = raw.iter().copied().filter(|&c| !blank(c)).collect();
        if let [d] = digits[..]
            && let Some(v) = (d as char).to_digit(16)
            && d.is_ascii_uppercase() | d.is_ascii_digit()
        {
            f.style = RegionStyle::New;
            f.japan = v & 1 != 0;
            f.japan_pal = v & 2 != 0;
            f.americas = v & 4 != 0;
            f.europe = v & 8 != 0;
        }
        f
    }

    /// The regions the field lists, in priority order: Americas, Japan,
    /// Europe, then domestic 50 Hz: the order this crate picks from when the
    /// user chose none.
    #[must_use]
    pub fn supported(&self) -> Vec<VideoRegion> {
        let mut v = Vec::new();
        if self.americas {
            v.push(VideoRegion::Americas);
        }
        if self.japan {
            v.push(VideoRegion::Japan);
        }
        if self.europe {
            v.push(VideoRegion::Europe);
        }
        if self.japan_pal {
            v.push(VideoRegion::JapanPal);
        }
        v
    }

    /// The region to run as when the user picked none: the first of
    /// [`supported`](Self::supported), or the Americas when the field lists
    /// none.
    #[must_use]
    pub fn preferred(&self) -> VideoRegion {
        self.supported()
            .first()
            .copied()
            .unwrap_or(VideoRegion::Americas)
    }

    /// The field as text.
    #[must_use]
    pub fn text(&self) -> String {
        crate::header::text(&self.raw)
    }
}
