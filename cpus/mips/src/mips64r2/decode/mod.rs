mod generated;

pub use generated::Encoding;

pub fn decode(word: u32) -> Option<Encoding> {
    generated::FORMS
        .iter()
        .find(|(_, mask, value, _)| word & mask == *value)
        .map(|&(enc, ..)| enc)
}

impl Encoding {
    pub fn name(self) -> &'static str {
        generated::NAMES[self as usize]
    }

    pub fn has_delay_slot(self) -> bool {
        matches!(
            self,
            Self::Beq | Self::Bne | Self::Bltz | Self::Bgez | Self::Bgtz | Self::Blez
        )
    }
}
