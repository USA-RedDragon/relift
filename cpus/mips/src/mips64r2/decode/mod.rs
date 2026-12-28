mod generated;

pub use generated::Encoding;

pub fn decode(word: u32) -> Option<Encoding> {
    let &(enc, ..) = generated::FORMS
        .iter()
        .find(|(_, mask, value, _)| word & mask == *value)?;
    let hint = (word >> 6) & 31;
    let source = (word >> 21) & 31;
    let destination = (word >> 11) & 31;
    match enc {
        Encoding::Jr if hint != 0 => None,
        Encoding::Jalr if hint != 0 || destination != 31 || source == destination => None,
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
            Self::Bc1f
                | Self::Bc1t
                | Self::Bc1fl
                | Self::Bc1tl
                | Self::Beq
                | Self::Bne
                | Self::Bltz
                | Self::Bgez
                | Self::Bgtz
                | Self::Blez
                | Self::J
                | Self::Jal
                | Self::Jr
                | Self::Jalr
        )
    }
}
