mod generated;

pub use generated::Encoding;

pub fn decode(word: u32) -> Option<Encoding> {
    let &(enc, ..) = generated::FORMS
        .iter()
        .find(|(_, mask, value, _)| word & mask == *value)?;
    let pos = (word >> 6) & 31;
    let top = (word >> 11) & 31;
    match enc {
        Encoding::Jr | Encoding::Jalr if pos != 0 => None,
        Encoding::Jalr if (word >> 21) & 31 == top => None,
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
            Self::Bc1f
                | Self::Bc1t
                | Self::Bc1fl
                | Self::Bc1tl
                | Self::Bne
                | Self::Beq
                | Self::Bltz
                | Self::Bltzal
                | Self::Bgez
                | Self::Bgezal
                | Self::Bgtz
                | Self::Blez
                | Self::J
                | Self::Jal
                | Self::Jr
                | Self::Jalr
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
