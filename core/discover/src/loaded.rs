//! Evidence for rediscovering code loaded into RAM, independent of the loader hardware.
//!
//! The guest proves a byte-identical load and a later reachable transfer. This module bounds
//! the evidence; it does not infer MMIO side effects or claim that the load ran.

use std::ops::Range;

/// The CPU instruction that requested or performed the load.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub struct LoadSite {
    /// Guest-defined loader CPU.
    pub cpu: u16,
    /// Guest-defined loader CPU mode.
    pub mode: u16,
    /// Instruction address on the loader CPU.
    pub pc: u64,
}

/// An address in one CPU's view of writable memory.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub struct RamAddress {
    /// Guest-defined destination CPU.
    pub cpu: u16,
    /// Guest-defined RAM mapping or bank in this CPU's view.
    pub memory: u16,
    /// Decode mode of the destination CPU.
    pub mode: u16,
    /// Mapped CPU address, normalized by the guest.
    pub addr: u64,
}

/// Evidence for a contiguous, byte-identical load from an immutable source.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub struct LoadRange<S> {
    site: LoadSite,
    source: S,
    source_offset: u64,
    destination: RamAddress,
    size: u64,
}

impl<S> LoadRange<S> {
    /// Records a nonempty load with nonwrapping source and destination bounds.
    /// The caller proves that both ranges fit their actual mappings and that the bytes agree.
    #[must_use]
    pub fn new(
        site: LoadSite,
        source: S,
        source_offset: u64,
        destination: RamAddress,
        size: u64,
    ) -> Option<Self> {
        source_offset.checked_add(size)?;
        destination.addr.checked_add(size)?;
        (size != 0).then_some(Self {
            site,
            source,
            source_offset,
            destination,
            size,
        })
    }

    /// Instruction responsible for the load; it may run on another CPU.
    #[must_use]
    pub fn site(&self) -> LoadSite {
        self.site
    }

    /// Immutable byte source, identified by the guest's analysis.
    #[must_use]
    pub fn source(&self) -> &S {
        &self.source
    }

    /// Byte offsets to materialize in that source (end exclusive).
    #[must_use]
    pub fn source_range(&self) -> Range<u64> {
        self.source_offset..self.source_offset + self.size
    }

    /// Start of the mapping that receives the load.
    #[must_use]
    pub fn destination(&self) -> RamAddress {
        self.destination
    }

    /// CPU addresses occupied by the load (end exclusive).
    #[must_use]
    pub fn destination_range(&self) -> Range<u64> {
        self.destination.addr..self.destination.addr + self.size
    }

    /// Whether two loads share any destination byte in the same CPU memory mapping.
    #[must_use]
    pub fn overlaps(&self, other: &Self) -> bool {
        let a = self.destination;
        let b = other.destination;
        a.cpu == b.cpu
            && a.memory == b.memory
            && a.addr < other.destination_range().end
            && b.addr < self.destination_range().end
    }

    /// Binds a proved reachable transfer within this load and in the same mapping.
    /// The caller is responsible for ordering, alignment, and intervening writes.
    #[must_use]
    pub fn entered_at(&self, entry: RamAddress) -> Option<EnteredLoad<'_, S>> {
        let dest = self.destination;
        (entry.cpu == dest.cpu
            && entry.memory == dest.memory
            && entry.mode == dest.mode
            && self.destination_range().contains(&entry.addr))
        .then_some(EnteredLoad { load: self, entry })
    }
}

/// A validated entry into an independently proved loaded range.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct EnteredLoad<'a, S> {
    load: &'a LoadRange<S>,
    entry: RamAddress,
}

impl<S> EnteredLoad<'_, S> {
    /// The load that supplies the bytes at the entry.
    #[must_use]
    pub fn load(&self) -> &LoadRange<S> {
        self.load
    }

    /// The reachable destination at which to root discovery.
    #[must_use]
    pub fn entry(&self) -> RamAddress {
        self.entry
    }

    /// Where the entry instruction starts in the immutable source.
    #[must_use]
    pub fn entry_source_offset(&self) -> u64 {
        self.load.source_offset + (self.entry.addr - self.load.destination.addr)
    }
}
