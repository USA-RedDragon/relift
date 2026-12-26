//! The machine a guest describes: what the CPU sees in each control state,
//! page by page, and how bus cycles change that state.

use relift_cpu_mos6502::Variant;
use relift_ir::IoMap;

/// A guest-defined source of bytes: main RAM, aux RAM, a language-card
/// bank, a slot ROM page, an expansion ROM, an OS ROM, a cartridge bank, an
/// extended RAM bank. Ids are the guest's, dense from 0, and are the `src`
/// of the runtime's code key and of `relift_ramcode::Place`.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub struct SourceId(pub u16);

/// What a source is, for discovery.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum SourceKind {
    /// Fixed bytes known at build time.
    Rom,
    /// Writable memory: code found there is lifted per content version.
    Ram,
    /// Hardware registers: never code.
    Io,
    /// Nothing drives the bus.
    Open,
}

/// One 256-byte page of the CPU's view.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub struct PageMap {
    /// The source.
    pub src: SourceId,
    /// The offset in the source of the page's first byte.
    pub off: u32,
}

impl PageMap {
    /// The source and offset of CPU address `a` in this page.
    #[must_use]
    pub fn at(self, a: u16) -> (SourceId, u32) {
        (self.src, self.off + u32::from(a & 0xFF))
    }
}

/// One bus cycle of an instruction, as the machine sees it.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct BusCycle {
    /// The address on the bus.
    pub addr: u16,
    /// A write (else a read).
    pub write: bool,
    /// The byte written, or for a read the byte read; `None` when not known.
    pub data: Option<u8>,
    /// The cycle's index in the instruction (0 is the opcode fetch).
    pub index: u8,
    /// The previous cycle of the instruction was a write (the second write
    /// of a read-modify-write follows the first on the next cycle; a mapper
    /// that ignores it says so here).
    pub prev_write: bool,
    /// On a write, the byte a ROM drives at `addr` in the current state,
    /// for boards with bus conflicts (the value the register sees is
    /// `data & rom`); `None` when no ROM drives it.
    pub rom: Option<u8>,
}

/// The control state a bus cycle leaves.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Access<C> {
    /// The new state (the old one when nothing changed).
    pub ctl: C,
    /// The cycle switched something with data discovery does not know; the
    /// state holds that part as not known and [`Machine::page_candidates`]
    /// gives what the affected windows can show.
    pub lost: bool,
}

/// An interrupt the CPU takes at an instruction boundary.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum Entry {
    /// IRQ (masked by I).
    Irq = 0,
    /// NMI (an edge).
    Nmi = 1,
    /// RESET.
    Reset = 2,
}

/// A guest's machine as discovery sees it. The control state is the
/// guest's: every soft switch, bank register, latch (a "the last access
/// was an odd read" flip-flop) and enable bit that changes what the CPU
/// sees. A part of it may be not known (a bank register after a store of a
/// value discovery did not know); [`Machine::page_candidates`] says what a
/// window whose part is not known can show, so the other windows keep what
/// is known.
pub trait Machine {
    /// The control state.
    type Ctl: Clone + Eq + Ord + std::hash::Hash + std::fmt::Debug;

    /// The CPU variant instructions are lifted for, chosen per build.
    fn variant(&self) -> Variant;

    /// Every state the machine can power on in (a mapper whose power-on
    /// state is undefined has several); discovery roots RESET in each.
    fn power_on(&self) -> Vec<Self::Ctl>;

    /// What two paths' control states both say: `a` when they agree, else a
    /// state whose differing parts are not known.
    fn join_ctl(&self, a: &Self::Ctl, b: &Self::Ctl) -> Self::Ctl;

    /// The page `page` (address >> 8) shows for data reads in `ctl`, when
    /// the part of the state that selects it is known.
    fn read_page(&self, ctl: &Self::Ctl, page: u8) -> PageMap;

    /// The pages `page` can show for opcode fetches and data reads in
    /// `ctl`: the one [`Machine::read_page`] gives when the window is known,
    /// every one the window can show when it is not. This covers the vector
    /// fetch at `$FFFA`-`$FFFF` too: an interrupt entry with its bank not
    /// known takes the vector from each candidate.
    fn page_candidates(&self, ctl: &Self::Ctl, page: u8) -> Vec<PageMap> {
        vec![self.read_page(ctl, page)]
    }

    /// `ctl` with the window that shows `page` taken to show `p`, one of
    /// its [`Machine::page_candidates`]: what a path that went on with that
    /// candidate knows from then on. The other windows keep what they knew.
    fn assume(&self, ctl: &Self::Ctl, page: u8, p: PageMap) -> Self::Ctl {
        let _ = (page, p);
        ctl.clone()
    }

    /// The page `page` shows for opcode fetches when it differs from reads.
    fn fetch_page(&self, ctl: &Self::Ctl, page: u8) -> PageMap {
        self.read_page(ctl, page)
    }

    /// Where a write to page `page` lands, or `None` when no memory takes
    /// it (ROM, I/O). The read page by default when it is RAM.
    fn write_page(&self, ctl: &Self::Ctl, page: u8) -> Option<PageMap> {
        let p = self.read_page(ctl, page);
        (self.source_kind(p.src) == SourceKind::Ram).then_some(p)
    }

    /// What a source is.
    fn source_kind(&self, src: SourceId) -> SourceKind;

    /// The source's name for reports and unit names: lowercase,
    /// `[a-z0-9_]`. RAM sources are named too (`main`, `aux`).
    fn source_name(&self, src: SourceId) -> String;

    /// The bytes of a ROM source.
    fn rom(&self, src: SourceId) -> Option<&[u8]>;

    /// The state after one bus cycle. Every data cycle of every lifted
    /// instruction comes here (opcode and operand fetches are not data
    /// cycles), reads too: dummy reads, both writes of a read-modify-write,
    /// the pushes and pulls of the stack (soft switches
    /// that flip on reads, latches that need two reads in a row, cartridges
    /// that switch by address, a mapper that ignores the second write of a
    /// read-modify-write).
    fn access(&self, ctl: &Self::Ctl, cycle: BusCycle) -> Access<Self::Ctl>;

    /// The byte a read of `addr` gives in `ctl` that discovery may rely on
    /// (a memory control register reading back the state); `None` for
    /// everything else.
    fn quiet_read(&self, ctl: &Self::Ctl, addr: u16) -> Option<u8> {
        let _ = (ctl, addr);
        None
    }

    /// The I/O map lifted code runs with.
    fn io_map(&self) -> IoMap;

    /// The addresses whose accesses change the control state (bank
    /// registers, soft switches): only after such an access does a lifted
    /// block leave through dispatch. Plain device stores stay direct.
    fn ctl_io_map(&self) -> IoMap;

    /// The addresses of the NMI, RESET and IRQ vectors.
    fn vectors(&self) -> [u16; 3] {
        [0xFFFA, 0xFFFC, 0xFFFE]
    }
}

/// RAM as the build-time run's devices see it.
pub trait RamView {
    /// The byte at `off` of RAM source `src`.
    fn get(&self, src: SourceId, off: u32) -> u8;
    /// Sets the byte at `off` of RAM source `src` (a device's write: a disk
    /// controller's sector, a DMA).
    fn set(&mut self, src: SourceId, off: u32, v: u8);
}

/// A machine the build-time concrete run can drive: its devices, their
/// interrupts and the scripted inputs.
pub trait ConcreteMachine: Machine {
    /// A scripted input.
    type Action;

    /// The byte a read of the I/O address `addr` gives at `cycle`, with its
    /// device side effects.
    fn io_read(&mut self, ctl: &mut Self::Ctl, addr: u16, cycle: u64, ram: &mut dyn RamView) -> u8;

    /// A write of `data` to the I/O address `addr` at `cycle`.
    fn io_write(
        &mut self,
        ctl: &mut Self::Ctl,
        addr: u16,
        data: u8,
        cycle: u64,
        ram: &mut dyn RamView,
    );

    /// Polled at every instruction boundary: the interrupt the machine
    /// raises now, if any. The runner takes NMI and RESET always and IRQ
    /// only while I is clear; a program that parks in `JMP *` and does its
    /// work in NMI runs that way.
    fn interrupt(&mut self, ctl: &Self::Ctl, cycle: u64) -> Option<Entry>;

    /// The CPU took `entry` (an NMI edge or RESET is consumed).
    fn ack(&mut self, entry: Entry) {
        let _ = entry;
    }

    /// Delivers a scripted input at `cycle`.
    fn input(&mut self, ctl: &mut Self::Ctl, action: &Self::Action, cycle: u64) {
        let _ = (ctl, action, cycle);
    }
}
