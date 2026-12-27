//! V810 roots, bus facts, interrupt masks and condition codes for shared discovery.
use crate::image::{Image, RESET, ROOT_STACK, WRAM, io_map, vector_roots};
use crate::report::{Report, Stats, UnresolvedKind};
use relift_cpu_v810::{Bus, Options, SyncPolicy, Variant, lift_bytes, regs};
use relift_discover::{
    arch::{Arch, Insn},
    engine::{
        Limits,
        mapped::{self, Fetch, Map, Mapping},
    },
    val::Val,
};
use relift_ir::Op;
use std::rc::Rc;

/// What discovery may spend.
#[derive(Clone, Copy, Debug)]
pub struct Config {
    /// Blocks evaluated at most.
    pub budget: u64,
}

impl Default for Config {
    fn default() -> Config {
        Config { budget: 2_000_000 }
    }
}

/// The lift options discovery and the guest share: the NVC under the
/// console's address map and its 16-bit bus.
#[must_use]
pub fn options() -> Options {
    let mut o = Options::new(io_map(), Variant::Nvc);
    o.sync = SyncPolicy::IoStores;
    o.bus = Bus::Halves;
    o
}

/// Discovers the code of the cartridge image `rom` from the reset vector
/// and every other vector slot.
#[must_use]
pub fn analyze(rom: &[u8], config: Config) -> Report {
    analyze_from(rom, RESET, &vector_roots(), config)
}

struct Cart<'a>(Image<'a>, Options);
/// Extra analysis slot for the register and immediate of CMP imm5.
const CMP: usize = regs::DECLS.len();
impl Arch for Cart<'_> {
    fn aw(&self) -> u32 {
        32
    }
    fn big(&self) -> bool {
        false
    }
    fn sp(&self) -> u16 {
        regs::SP.index() as u16
    }
    fn arg_slots(&self) -> &'static [u16] {
        &[]
    }
    fn aligned(&self, _: u8) -> bool {
        false
    }
    fn lift(&self, _: u64) -> Option<Rc<Insn>> {
        None
    }
    fn insn_addr(&self, pc: u64) -> Option<u32> {
        Some(pc as u32)
    }
    fn code(&self, a: u32) -> bool {
        a & 1 == 0 && self.0.fetch(a).is_some()
    }
    fn rom(&self, a: u32, n: u8) -> Option<u32> {
        if n > 4 {
            return None;
        }
        let mut v = 0;
        for i in 0..u32::from(n) {
            v |= u32::from(self.0.byte(a.wrapping_add(i))?) << (i * 8);
        }
        Some(v)
    }
    fn ram(&self, a: u32) -> Option<u32> {
        if Image::in_wram(a) {
            Some(WRAM | (a & 0xffff))
        } else {
            (a >> 16 == ROOT_STACK >> 16).then_some(a)
        }
    }
    fn entry(&self) -> Vec<Val> {
        let mut r = vec![Val::Top; CMP + 1];
        r[0] = Val::K(0);
        r
    }
    fn fixup(&self, _: &mut [Val]) {}
    fn halts(&self, _: &str, _: &[Val]) -> bool {
        false
    }
    fn halt(&self) -> Option<u64> {
        None
    }
    fn low(&self) -> u32 {
        0
    }
}
impl Map for Cart<'_> {
    fn source(&self, _: u64, _: Option<u32>) -> Option<u32> {
        Some(0)
    }
    fn window(&self, _: u64) -> bool {
        false
    }
    fn banks(&self) -> u32 {
        1
    }
    fn byte(&self, a: u32, _: Option<u32>) -> Option<u8> {
        self.0.byte(a)
    }
    fn fetch(&self, pc: u64, _: Option<u32>) -> Option<Fetch> {
        let word = self.0.fetch(pc as u32)?;
        let l = lift_bytes(&word, pc, &self.1).ok()?;
        (!l.illegal).then(|| Fetch {
            block: if l
                .block
                .insts
                .iter()
                .any(|i| matches!(i.op, Op::Extract(..)) && i.width.is_some_and(|w| w.bits() > 32))
            {
                relift_ir::simplify(&l.block)
            } else {
                l.block
            },
            bytes: word[..l.len as usize].to_vec(),
            interrupt_return: u16::from_le_bytes([word[0], word[1]]) >> 10 == 0b01_1001,
            resume: None,
        })
    }
    fn asynchronous(&self) -> Vec<Val> {
        let mut r = self.entry();
        r[regs::SP.index()] = Val::K(ROOT_STACK);
        r
    }
    fn write(&self, _: &mut Mapping, _: std::ops::RangeInclusive<u32>, _: Option<u32>) {}
    fn masked(&self, _: Mapping, r: &[Val]) -> u32 {
        if [regs::ID, regs::EP, regs::NP]
            .into_iter()
            .any(|i| r[i.index()] == Val::K(1))
        {
            u32::MAX
        } else {
            0
        }
    }
    fn widen_after(&self) -> u16 {
        8
    }
    fn link_depth(&self) -> usize {
        8
    }
    fn interrupt_group(&self, _: usize) -> usize {
        0
    }
    fn finite_transfers(&self) -> bool {
        true
    }
    /// Keep the unsigned bound only while neither the operand nor carry changes.
    fn select(
        &self,
        _: &mut Mapping,
        b: &relift_ir::Block,
        r: &mut [Val],
        _: &[(std::ops::RangeInclusive<u32>, Option<u32>)],
    ) -> bool {
        let saved = r[CMP].k().map(|v| (v >> 5) as usize);
        if b.insts
            .iter()
            .any(|i| matches!(i.op, Op::Set(x,_) if x==regs::CY || Some(x.index())==saved))
        {
            let word = self.0.fetch(b.pc as u32).unwrap();
            let h = u16::from_le_bytes([word[0], word[1]]);
            r[CMP] = if h >> 10 == 0b01_0011 && h & 31 < 16 {
                Val::K(u32::from(h & 1023))
            } else {
                Val::Top
            };
        }
        false
    }
    fn refine(&self, f: &Fetch, taken: bool, r: &mut [Val]) -> bool {
        let h = u16::from_le_bytes([f.bytes[0], f.bytes[1]]);
        let Some(c) = r[CMP].k() else { return false };
        if h >> 13 != 4 || (h >> 9) & 15 != if taken { 1 } else { 9 } {
            return false;
        }
        let slot = &mut r[(c >> 5) as usize];
        let upper = c & 31;
        let v = Val::of(slot.elems().map_or_else(
            || (0..upper).collect(),
            |xs| xs.into_iter().filter(|x| *x < upper).collect(),
        ));
        if !v.konst() || *slot == v {
            return false;
        }
        *slot = v;
        true
    }
}

/// Follow the reset entry and the caller-supplied interrupt roots.
#[must_use]
pub fn analyze_from(rom: &[u8], reset: u32, handlers: &[u32], config: Config) -> Report {
    let map = Cart(Image::new(rom), options());
    let mut r = Report::default();
    let mut vectors = Vec::new();
    for pc in std::iter::once(reset).chain(handlers.iter().copied()) {
        if !map.code(pc) {
            r.unresolved
                .entry(pc)
                .or_default()
                .insert(UnresolvedKind::Unmapped);
            continue;
        }
        if r.entries.insert(pc) && pc != reset {
            vectors.push(u64::from(pc))
        }
    }
    let out = mapped::discover(
        &map,
        (u64::from(reset), Mapping::default()),
        &vectors,
        &[],
        Limits {
            steps: config.budget,
        },
        mapped::Lifts::Retain,
    );
    r.instructions = out
        .code
        .into_iter()
        .map(|(s, b)| (s.addr, b.len() as u8))
        .collect();
    r.entries.extend(out.entries.into_iter().map(|s| s.addr));
    r.tables = out.tables.into_iter().map(|(s, t)| (s.addr, t)).collect();
    for s in out.unmatched_returns {
        r.unresolved
            .entry(s.addr)
            .or_default()
            .insert(UnresolvedKind::Return);
    }
    for (s, ms) in out.misses {
        for m in ms {
            let kind = match m {
                mapped::Miss::Outside(a) if Image::in_wram(a) => UnresolvedKind::Ram,
                mapped::Miss::Outside(_) | mapped::Miss::Changed => UnresolvedKind::Unmapped,
                mapped::Miss::Invalid if !map.code(s.addr) => UnresolvedKind::Unmapped,
                mapped::Miss::Invalid => UnresolvedKind::Lift,
                mapped::Miss::Computed => UnresolvedKind::Jump,
            };
            r.unresolved.entry(s.addr).or_default().insert(kind);
        }
    }
    r.stats = Stats {
        steps: out.steps,
        keys: out.keys,
        bounded: out.bounded,
        truncated: out.truncated,
    };
    r
}
