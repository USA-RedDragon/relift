//! The members of the 6502 family the model covers. Each is a value of the
//! model's `Variant` register, fixed per template set at generation time
//! (`cpus/mos6502/gen`).

/// A CPU of the 6502 family.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Hash)]
pub enum Variant {
    /// The NMOS 6502 (and the 6507, which has fewer address pins).
    #[default]
    Nmos,
    /// The 65SC02 (GTE, CMD and VLSI parts): the CMOS instructions without
    /// the bit instructions (RMB SMB BBR BBS), WAI and STP, whose opcodes
    /// are one-byte, one-cycle NOPs.
    Sc02,
    /// The Synertek 65C02, which SingleStepTests 65x02 also calls the
    /// 65SC02: as [`Variant::Sc02`], but with the NOP widths of its
    /// SingleStepTests data for the bit instruction, WAI and STP opcodes.
    Synertek,
    /// The Rockwell 65C02: the 65SC02 with RMB SMB BBR BBS.
    Rockwell,
    /// The WDC 65C02: the Rockwell set with WAI and STP.
    Wdc,
    /// The MOS 6510 of the Commodore 64: the NMOS 6502 core with a six-bit
    /// I/O port at `$0000` (direction) and `$0001` (data) and the RDY and
    /// AEC inputs the VIC-II stalls it with. It executes the NMOS
    /// templates; the port and the stalls are the machine's bus, not the
    /// model's.
    Mos6510,
    /// The Hudson HuC6280 of the PC Engine: a 65C02 with the MMU registers,
    /// block transfers, the VDC port stores, the T flag and its own
    /// instructions.
    HuC6280,
    /// The Ricoh RP2A03 of the NES and Famicom (and the RP2A07 of the PAL
    /// NES): the NMOS 6502 whose ALU has no decimal mode. D is kept in P
    /// and pushed, but ADC, SBC and ARR are always binary.
    Rp2a03,
}

impl Variant {
    /// Every variant.
    pub const ALL: [Variant; 8] = [
        Variant::Nmos,
        Variant::Mos6510,
        Variant::Sc02,
        Variant::Synertek,
        Variant::Rockwell,
        Variant::Wdc,
        Variant::HuC6280,
        Variant::Rp2a03,
    ];

    /// The generated template set: 0 NMOS and 6510, 1 65SC02, 2 Rockwell, 3
    /// WDC, 4 HuC6280, 5 RP2A03, 6 Synertek. It is the value of the model's
    /// `Variant` register.
    pub fn set(self) -> u8 {
        match self {
            Variant::Nmos | Variant::Mos6510 => 0,
            Variant::Sc02 => 1,
            Variant::Rockwell => 2,
            Variant::Wdc => 3,
            Variant::HuC6280 => 4,
            Variant::Rp2a03 => 5,
            Variant::Synertek => 6,
        }
    }

    /// A CMOS part (every variant but the NMOS 6502, the 6510 and the RP2A03).
    pub fn cmos(self) -> bool {
        !matches!(self, Variant::Nmos | Variant::Mos6510 | Variant::Rp2a03)
    }

    /// The addresses of the on-chip I/O port (direction, then data), for
    /// a CPU that has one: the machine's bus serves them before memory.
    pub fn io_port(self) -> Option<[u16; 2]> {
        match self {
            Variant::Mos6510 => Some([0x0000, 0x0001]),
            _ => None,
        }
    }

    /// The width of a bus address: 16 bits, or the HuC6280's 21-bit
    /// physical address after its MMU.
    pub fn bus_width(self) -> relift_ir::Width {
        match self {
            Variant::HuC6280 => relift_ir::Width::new(21),
            _ => relift_ir::Width::W16,
        }
    }

    /// How many interrupt entries the variant has ([`crate::Entry`]): IRQ,
    /// NMI and RESET, and on the HuC6280 TIMER and IRQ2.
    pub fn entries(self) -> u8 {
        match self {
            Variant::HuC6280 => 5,
            _ => 3,
        }
    }
}
