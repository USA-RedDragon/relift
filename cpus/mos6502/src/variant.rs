//! The members of the 6502 family the model covers. Each is a value of the
//! model's `Variant` register, fixed per template set at generation time
//! (`cpus/mos6502/gen`).

/// A CPU of the 6502 family.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Hash)]
pub enum Variant {
    /// The NMOS 6502 (and the 6507, which has fewer address pins).
    #[default]
    Nmos,
    /// The 65SC02: the CMOS instructions without the bit instructions
    /// (RMB SMB BBR BBS), WAI and STP. The same template set as
    /// [`Variant::Synertek`].
    Sc02,
    /// The Synertek 65C02, which SingleStepTests 65x02 also calls the
    /// 65SC02.
    Synertek,
    /// The Rockwell 65C02: the 65SC02 with RMB SMB BBR BBS.
    Rockwell,
    /// The WDC 65C02: the Rockwell set with WAI and STP.
    Wdc,
    /// The Hudson HuC6280 of the PC Engine: a 65C02 with the MMU registers,
    /// block transfers, the VDC port stores, the T flag and its own
    /// instructions.
    HuC6280,
}

impl Variant {
    /// Every variant.
    pub const ALL: [Variant; 6] = [
        Variant::Nmos,
        Variant::Sc02,
        Variant::Synertek,
        Variant::Rockwell,
        Variant::Wdc,
        Variant::HuC6280,
    ];

    /// The generated template set: 0 NMOS, 1 65SC02 and Synertek, 2
    /// Rockwell, 3 WDC, 4 HuC6280. It is the value of the model's `Variant`
    /// register.
    pub fn set(self) -> u8 {
        match self {
            Variant::Nmos => 0,
            Variant::Sc02 | Variant::Synertek => 1,
            Variant::Rockwell => 2,
            Variant::Wdc => 3,
            Variant::HuC6280 => 4,
        }
    }

    /// A CMOS part (every variant but the NMOS 6502).
    pub fn cmos(self) -> bool {
        self != Variant::Nmos
    }
}
