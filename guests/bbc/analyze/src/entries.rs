//! The places code starts: the hardware vectors, the default targets of the
//! indirection vectors the MOS copies to `$0200`, and each sideways ROM's
//! service and language entries.

use relift_bbc_formats::{Cpu, RomHeader};

use crate::stops::{Stop, StopKind};

/// The indirection vectors the MOS keeps at `$0200` to `$0235`: address and
/// name. The reset code copies their defaults there from its own table.
pub const VECTORS: [(u16, &str); 27] = [
    (0x0200, "USERV"),
    (0x0202, "BRKV"),
    (0x0204, "IRQ1V"),
    (0x0206, "IRQ2V"),
    (0x0208, "CLIV"),
    (0x020A, "BYTEV"),
    (0x020C, "WORDV"),
    (0x020E, "WRCHV"),
    (0x0210, "RDCHV"),
    (0x0212, "FILEV"),
    (0x0214, "ARGSV"),
    (0x0216, "BGETV"),
    (0x0218, "BPUTV"),
    (0x021A, "GBPBV"),
    (0x021C, "FINDV"),
    (0x021E, "FSCV"),
    (0x0220, "EVNTV"),
    (0x0222, "UPTV"),
    (0x0224, "NETV"),
    (0x0226, "VDUV"),
    (0x0228, "KEYV"),
    (0x022A, "INSV"),
    (0x022C, "REMV"),
    (0x022E, "CNPV"),
    (0x0230, "IND1V"),
    (0x0232, "IND2V"),
    (0x0234, "IND3V"),
];

/// Where the MOS ROM image starts in the CPU's view.
pub const OS_BASE: u16 = 0xC000;
/// The size of the MOS image.
pub const OS_SIZE: usize = 0x4000;
/// The NMI, RESET and IRQ vectors.
pub const HARDWARE_VECTORS: [(u16, Why); 3] =
    [(0xFFFA, Why::Nmi), (0xFFFC, Why::Reset), (0xFFFE, Why::Irq)];

/// Why an address is an entry.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum Why {
    /// The NMI vector.
    Nmi,
    /// The RESET vector.
    Reset,
    /// The IRQ vector.
    Irq,
    /// A sideways ROM's service entry.
    Service,
    /// A sideways ROM's language entry.
    Language,
}

/// One entry: the bank it belongs to and its address.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub struct Entry {
    /// `None` for the MOS, a slot for a sideways ROM.
    pub slot: Option<u8>,
    /// The address.
    pub addr: u16,
    /// Why.
    pub why: Why,
}

/// The entries of the MOS and of each `(slot, image)` sideways ROM, and the
/// stops for an image that cannot be taken: a wrong MOS size, a ROM with no
/// header, a ROM for another processor. The MOS indirection vectors' default
/// targets are not here: they come from running the reset code, which the
/// shared discovery's concrete run does.
pub fn entries(os: &[u8], roms: &[(u8, &[u8])]) -> (Vec<Entry>, Vec<Stop>) {
    let mut out = Vec::new();
    let mut stops = Vec::new();
    if os.len() == OS_SIZE {
        for (v, why) in HARDWARE_VECTORS {
            let at = usize::from(v - OS_BASE);
            out.push(Entry {
                slot: None,
                addr: u16::from_le_bytes([os[at], os[at + 1]]),
                why,
            });
        }
    } else {
        stops.push(Stop {
            slot: None,
            addr: OS_BASE,
            kind: StopKind::Image(format!("the MOS is {} bytes, not {OS_SIZE}", os.len())),
        });
    }
    for (slot, bytes) in roms {
        let stop = |kind| Stop {
            slot: Some(*slot),
            addr: 0x8000,
            kind,
        };
        let h = match RomHeader::parse(bytes) {
            Ok(h) => h,
            Err(e) => {
                stops.push(stop(StopKind::Image(e.to_string())));
                continue;
            }
        };
        if !matches!(h.cpu, Cpu::Basic6502 | Cpu::Code6502) {
            stops.push(stop(StopKind::Image(format!(
                "not 6502 code ({})",
                h.cpu.name()
            ))));
            continue;
        }
        for (at, resolved, why) in [
            (0x8003, h.service_entry, Why::Service),
            (0x8000, h.language_entry, Why::Language),
        ] {
            if resolved.is_none() {
                continue;
            }
            for addr in std::iter::once(at).chain(resolved.filter(|r| *r != at)) {
                out.push(Entry {
                    slot: Some(*slot),
                    addr,
                    why,
                });
            }
        }
    }
    (out, stops)
}
