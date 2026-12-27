mod generated;

pub use generated::Encoding;

pub fn decode(word: u32) -> Option<Encoding> {
    let &(enc, ..) = generated::FORMS
        .iter()
        .find(|(_, mask, value, _)| word & mask == *value)?;
    let pos = (word >> 6) & 31;
    let top = (word >> 11) & 31;
    match enc {
        Encoding::Clz | Encoding::Clo if (word >> 16) & 31 != top => None,
        Encoding::Sync if word != 0x0000_000f => None,
        Encoding::Ext if pos + top >= 32 => None,
        Encoding::Ins if top < pos => None,
        _ => Some(enc),
    }
}

impl Encoding {
    pub fn name(self) -> &'static str {
        generated::NAMES[self as usize]
    }

    pub fn has_delay_slot(self) -> bool {
        matches!(
            self,
            Self::Bne
                | Self::Beql
                | Self::Bnel
                | Self::Bltzl
                | Self::Bltzall
                | Self::Bgezl
                | Self::Bgezall
                | Self::Bgtzl
                | Self::Blezl
        )
    }
}
