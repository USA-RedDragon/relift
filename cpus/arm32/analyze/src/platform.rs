//! What discovery needs to know about the machine the code runs on.

use relift_cpu_arm32::decode::Profile;

use crate::loc::Loc;

/// What a memory address holds, as discovery sees it.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum Kind {
    /// The code image: bytes that never change, read as constants.
    Image,
    /// Work RAM: code there runs from the copies discovery proves.
    Ram,
    /// The BIOS: calls into it are left unresolved.
    Bios,
    /// Anything else (I/O, video memory, save memory, unmapped).
    Other,
}

/// What a BIOS call (`SWI`/`SVC`) does.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum BiosCall {
    /// It returns and leaves `r4`-`r14` as they were.
    Returns,
    /// It never returns (a reset).
    NoReturn,
    /// `CpuSet`: `r0` source, `r1` destination, `r2` count and mode.
    CpuSet,
    /// `CpuFastSet`: `r0` source, `r1` destination, `r2` word count.
    CpuFastSet,
}

/// A DMA channel enabled with the register values at that point: the
/// values not known are `None`.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Dma {
    /// The channel.
    pub channel: u8,
    /// The source address.
    pub src: Option<u32>,
    /// The destination address.
    pub dst: Option<u32>,
    /// The count register.
    pub count: Option<u32>,
    /// The control register.
    pub control: u16,
}

/// The machine the code runs on: its CPU profile, memory map, code image
/// and the meaning of its BIOS calls, DMA and IRQ vector.
pub trait Platform {
    /// The CPU profile instructions are lifted for.
    fn profile(&self) -> Profile;

    /// What `addr` holds.
    fn kind(&self, addr: u32) -> Kind;

    /// The image bytes at `addr..addr + n`, when they are all in the image.
    fn image(&self, addr: u32, n: u32) -> Option<&[u8]>;

    /// Whether a word holding `addr` names code in the image: the entries
    /// of tables of code addresses and the code addresses taken.
    fn code_addr(&self, addr: u32) -> bool;

    /// Whether a word stored at the RAM address `addr` installs the IRQ
    /// handler.
    fn irq_vector(&self, addr: u32) -> bool;

    /// The RAM address the CPU takes an IRQ at when the program puts its
    /// own exception vectors there (ARM code), and a mirror of it the
    /// program may copy its vectors to instead; or `None`. Once a copy
    /// holds either, the entry is an interrupt root.
    fn irq_entry(&self) -> Option<(u32, u32)> {
        None
    }

    /// What BIOS call `number` does.
    fn bios_call(&self, number: u8) -> BiosCall;

    /// The call number of the `SWI`/`SVC` instruction `word`: the GBA and
    /// DS BIOS read bits 16 to 23 of an ARM word (the low byte of a Thumb
    /// halfword); a kernel that reads the low byte of both says so here.
    fn swi_number(&self, word: u32, thumb: bool) -> u8 {
        if thumb {
            (word & 0xFF) as u8
        } else {
            ((word >> 16) & 0xFF) as u8
        }
    }

    /// An instruction word that stands in, for discovery only, for `word`
    /// when the profile does not lift it: one with the same effect on what
    /// discovery tracks (the core registers, the flags, the stack pointer
    /// and the flow). `None` leaves `word` an undefined instruction.
    fn stand_in(&self, word: u32, thumb: bool) -> Option<u32> {
        let _ = (word, thumb);
        None
    }

    fn bios_copy(
        &self,
        call: BiosCall,
        src: u32,
        dst: u32,
        control: u32,
    ) -> Option<(u32, u32, u32)> {
        let _ = (call, src, dst, control);
        None
    }

    /// The copy an immediate DMA transfer makes: source, destination and
    /// length in bytes; `None` when it makes none discovery can prove.
    fn dma(&self, d: &Dma) -> Option<(u32, u32, u32)>;

    /// The image as segments, base and bytes, for the scan of every image
    /// word ([`crate::Options::scan_words`]); where segments overlap, the
    /// last one holding an address is the one it is in.
    fn segments(&self) -> Vec<(u32, &[u8])> {
        Vec::new()
    }

    /// Whether independently resumed code can observe a different processor
    /// mode from the mode of the discovered callers.
    fn dynamic_caller_mode(&self, _entry: Loc) -> bool {
        false
    }

    /// Whether `addr` is code of another unit, analyzed in a run of its
    /// own: a call there returns and keeps what the procedure call
    /// standard keeps.
    fn external(&self, addr: u32) -> bool {
        let _ = addr;
        false
    }

    /// Whether code at `addr` is this run's to find through the code
    /// addresses it takes: in a run of one unit over others, the
    /// candidates in the others are left to their own runs.
    fn owns(&self, addr: u32) -> bool {
        let _ = addr;
        true
    }

    /// Whether the image is loaded into writable memory, where any store
    /// the analysis cannot place may change a word: a load from the image
    /// other than of a literal then gives the word's symbol rather than
    /// its value, and the value serves only to resolve computed transfers
    /// through it.
    fn image_writable(&self) -> bool {
        false
    }

    /// An initialized code window that can also hold proven runtime copies.
    fn copyable_code(&self) -> Option<std::ops::Range<u32>> {
        None
    }
}
