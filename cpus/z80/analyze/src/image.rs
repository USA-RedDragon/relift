use crate::state::{Mem, State};

/// What a CPU address shows on a path.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Byte {
    /// The byte at this offset of the ROM image.
    Rom(u32),
    /// This RAM cell.
    Ram(u16),
    /// The byte at this offset of the BIOS.
    Bios(u16),
    /// The byte at this offset of a separately mapped cartridge.
    Cart(u32),
    /// A constant (open bus, a mapper's read-back).
    Value(u8),
    /// Not known: a bank register or a slot is not.
    Unknown,
}

/// The machine around the CPU as the discovery sees it: what each address
/// shows given the mapper registers of a path, and which stores and port
/// writes set those registers.
pub trait Machine {
    /// What `addr` shows in `st`.
    fn locate(&self, st: &State, addr: u16) -> Byte;
    /// The byte at `off` of the ROM image ([`Byte::Rom`]).
    fn rom_byte(&self, off: u32) -> u8;
    /// The byte at `off` of a cartridge ([`Byte::Cart`]).
    fn cart_byte(&self, _off: u32) -> u8 {
        0xFF
    }
    /// The byte at `off` of the BIOS ([`Byte::Bios`]).
    fn bios_byte(&self, _off: u16) -> u8 {
        0xFF
    }
    /// The mapper register a store to `addr` sets.
    fn mapper_write(&self, _st: &State, _addr: u16) -> Option<MapperReg> {
        None
    }
    /// The mapper register an OUT or IN of `port` reaches.
    fn port_reg(&self, _port: u8) -> Option<MapperReg> {
        None
    }
    /// Whether the mapper decodes the low byte even if the high byte is unknown.
    fn port_low_byte(&self) -> bool {
        false
    }
    /// Whether an IN can read its mapper register with an unknown high byte.
    fn port_read_low_byte(&self) -> bool {
        self.port_low_byte()
    }
    /// The bank a read of `addr` selects at 0xC000.
    fn read_select(&self, _addr: u16) -> Option<u32> {
        None
    }
    /// The banks at power on.
    fn power_on(&self) -> [u32; 4];
    /// The control register at power on.
    fn power_ctl(&self) -> u32 {
        0
    }
    /// The RAM layout.
    fn mem(&self) -> Mem;
    /// The number of visits to one address before joining a path.
    fn run_visits(&self) -> u16 {
        256
    }
    /// Whether to fork a path over several known RAM instruction bytes.
    fn fork_ram_bytes(&self) -> bool {
        false
    }
    /// Track paths to code copied from ROM into RAM.
    fn static_copies(&self) -> bool {
        false
    }
    fn instruction_fits(&self, _source: Byte, _addr: u16, _len: u8) -> bool {
        true
    }
    /// Discover a callee independently of its caller's return address.
    fn summaries(&self) -> bool {
        false
    }
    /// Use explicit SP initialization as the top-level stack base.
    fn entry_stack(&self) -> bool {
        false
    }
    /// Speculatively add code to lift without changing the actual RST edge.
    fn paged_call(&self, _st: &State, _pc: u16, _bytes: &[u8]) -> Option<PagedCall> {
        None
    }
}

/// One optional paged discovery seed; not a resolved transfer.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct PagedCall {
    pub slot: usize,
    pub bank: u32,
    pub target: u16,
}

/// A mapper register a store or port write sets.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum MapperReg {
    /// The bank of CPU slot `n` (`State::banks`).
    Bank(usize),
    /// The control register (`State::ctl`).
    Control,
}
