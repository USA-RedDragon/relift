//! HLE boot: what the IPL leaves before it jumps to a DOL, without
//! running any Nintendo code. MEM1 holds the sections at their physical
//! addresses (the virtual address less 0x80000000), the BSS is zero, and
//! the low-memory globals that programs read are filled in. Translation is
//! on with the BATs mapping 0x80000000 (cached) and 0xC0000000 (uncached)
//! onto physical memory, which the bus does by address.

use relift_gc_formats::dol::{self, Dol};

/// Size of MEM1, the GameCube's main memory.
pub const MEM1_SIZE: usize = 24 << 20;

/// Bus clock of the GameCube (Hz), at 0x800000F8.
pub const BUS_CLOCK: u32 = 162_000_000;
/// CPU clock of the GameCube (Hz), at 0x800000FC.
pub const CPU_CLOCK: u32 = 486_000_000;

/// The MSR the IPL leaves: RI, DR, IR and FP set.
pub const BOOT_MSR: u32 = 0x2032;
/// HID2 the IPL leaves: paired singles, the write gather pipe and the
/// quantized loads and stores enabled.
pub const BOOT_HID2: u32 = 0xE000_0000;
/// The supervisor SPRs the IPL leaves, by SPR number: HID0, and the BATs
/// mapping 0x80000000 (IBAT0, DBAT0) and 0xC0000000 uncached (DBAT1).
/// Values as Dolphin's boot gives them (facts from its BS2 emulation); the
/// runtime's `rl_gc_boot_cpu` sets the same.
pub const BOOT_SPRS: &[(u32, u32)] = &[
    (1008, 0x0011_C464),
    (528, 0x8000_1FFF),
    (529, 0x0000_0002),
    (536, 0x8000_1FFF),
    (537, 0x0000_0002),
    (538, 0xC000_1FFF),
    (539, 0x0000_002A),
];

/// A booted program: MEM1's contents and where to start.
pub struct Image {
    /// MEM1, physical address 0 upward.
    pub mem1: Vec<u8>,
    /// The entry point (a virtual address).
    pub entry: u32,
}

/// Why a DOL cannot be booted.
#[derive(Debug)]
pub enum Error {
    /// The file is not a DOL.
    Dol(dol::Error),
    /// A section or the BSS lies outside MEM1's cached or uncached window.
    OutsideMem1(u32),
}

impl std::fmt::Display for Error {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            Error::Dol(e) => e.fmt(f),
            Error::OutsideMem1(a) => write!(f, "{a:#010x} is outside MEM1"),
        }
    }
}

impl std::error::Error for Error {}

/// The physical offset in MEM1 of `addr`, when all `len` bytes from it are
/// in MEM1's cached (0x80000000) or uncached (0xC0000000) window, or its
/// physical window at 0, where code running with translation off (the
/// exception vectors, MSR[IR] and MSR[DR] clear) reaches it. relift does not
/// model translation, so the physical window is memory in every mode.
pub fn mem1_offset(addr: u32, len: u32) -> Option<usize> {
    let phys = match addr >> 28 {
        0x0 => addr,
        0x8 => addr - 0x8000_0000,
        0xC => addr - 0xC000_0000,
        _ => return None,
    };
    (u64::from(phys) + u64::from(len) <= MEM1_SIZE as u64).then_some(phys as usize)
}

fn put(mem: &mut [u8], off: usize, v: u32) {
    mem[off..off + 4].copy_from_slice(&v.to_be_bytes());
}

/// Lays `file` (a DOL) into a fresh MEM1 as the IPL would.
pub fn boot_dol(file: &[u8]) -> Result<Image, Error> {
    let d = Dol::parse(file).map_err(Error::Dol)?;
    let mut mem1 = vec![0u8; MEM1_SIZE];
    for s in &d.sections {
        let off = mem1_offset(s.addr, s.size).ok_or(Error::OutsideMem1(s.addr))?;
        mem1[off..off + s.size as usize].copy_from_slice(d.bytes(file, s));
    }
    if d.bss_size != 0 {
        mem1_offset(d.bss_addr, d.bss_size).ok_or(Error::OutsideMem1(d.bss_addr))?;
    }
    // Low-memory globals (YAGCD): boot magic, version, memory size,
    // console type (retail), arena top, simulated memory size, clocks.
    put(&mut mem1, 0x20, 0x0D15_EA5E);
    put(&mut mem1, 0x24, 1);
    put(&mut mem1, 0x28, MEM1_SIZE as u32);
    put(&mut mem1, 0x2C, 1);
    put(&mut mem1, 0x34, 0x8170_0000);
    put(&mut mem1, 0xF0, MEM1_SIZE as u32);
    put(&mut mem1, 0xF8, BUS_CLOCK);
    put(&mut mem1, 0xFC, CPU_CLOCK);
    Ok(Image {
        mem1,
        entry: d.entry,
    })
}
