//! Map the CPU bus, vectors and transfer diagnostics to shared discovery.
use super::*;
use relift_cpu_mos6502::regs;
use relift_discover::{
    arch::{Arch, Insn},
    engine::{
        Limits,
        mapped::{self, Fetch, Map, Mapping},
    },
    val::Val,
};
use std::rc::Rc;
struct Cart<'a>(&'a Image, Options, Vec<u64>, u32);
impl Arch for Cart<'_> {
    fn aw(&self) -> u32 {
        16
    }
    fn big(&self) -> bool {
        false
    }
    fn sp(&self) -> u16 {
        regs::S.index() as u16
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
        (pc <= 0xffff).then_some(pc as u32)
    }
    fn code(&self, a: u32) -> bool {
        a <= 0xffff
    }
    fn rom(&self, a: u32, n: u8) -> Option<u32> {
        (n == 1)
            .then(|| self.0.rom_byte(a as u16, None))
            .flatten()
            .map(u32::from)
    }
    fn ram(&self, a: u32) -> Option<u32> {
        ((2..RAM_LEN as u32).contains(&a)).then_some(a)
    }
    fn entry(&self) -> Vec<Val> {
        vec![Val::Top; regs::DECLS.len()]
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

/// Fanout carries only the three direction and three latch bits visible
/// to the PLA. It cannot answer a read of the full direction register.
const PIN_STATES: u32 = 1 << 6;

fn pins(bank: u32) -> (u8, u8) {
    if bank < PIN_STATES {
        ((bank >> 3) as u8, (bank & 7) as u8)
    } else {
        ((bank >> 8) as u8, bank as u8)
    }
}
fn mode(bank: u32) -> u8 {
    let (d, p) = pins(bank);
    lines_of(d, p)
}
fn packed(d: u8, p: u8) -> u32 {
    0x10000 | (u32::from(d) << 8) | u32::from(p)
}
impl Map for Cart<'_> {
    fn has_reset(&self) -> bool {
        self.0.has_kernal() || self.0.ultimax()
    }
    fn writes_bank(&self, r: &std::ops::RangeInclusive<u32>) -> bool {
        *r.start() <= 1
    }
    fn join_history(&self) -> bool {
        true
    }
    fn precise_interrupt_writes(&self) -> bool {
        true
    }
    fn separate_interrupt_banks(&self) -> bool {
        true
    }
    fn observes_stores(&self) -> bool {
        true
    }
    fn root_mapping(&self, pc: u64, mut reset: Mapping) -> Mapping {
        if is_entry(pc) || self.0.ultimax() && cbm80_vectors(self.0).contains(&real(pc)) {
            reset.bank = Some(packed(7, LINES_ALL));
        }
        reset
    }
    fn reset_roots(&self) -> &[u64] {
        &self.2
    }
    fn distinct_states(&self) -> u32 {
        self.3
    }
    fn source(&self, pc: u64, b: Option<u32>) -> Option<u32> {
        if is_entry(pc) {
            Some(SRC_RAM)
        } else {
            Some(self.0.source(real(pc), mode(b?)))
        }
    }
    fn window(&self, pc: u64) -> bool {
        !is_entry(pc)
    }
    fn banks(&self) -> u32 {
        PIN_STATES
    }
    fn executable(&self, pc: u64, b: Option<u32>) -> bool {
        if pc > 0xffff {
            return true;
        }
        self.source(pc, b).is_some_and(|src| {
            !matches!(src, SRC_IO | SRC_CHAR) && self.0.byte_in(real(pc), src).is_some()
        })
    }
    fn leaves_source(&self, pc: u64, t: u64, b: Option<u32>, after: Option<u32>) -> bool {
        b != after
            && !is_entry(t)
            && self.source(pc, b).is_some_and(|src| {
                src != SRC_RAM
                    && self.0.byte_in(real(t), src).is_some()
                    && self
                        .0
                        .sources(real(t), after.map(mode))
                        .iter()
                        .all(|(s, _)| *s != src)
            })
    }
    fn pointer_slot(&self, a: u32) -> bool {
        is_vector(a as u16)
    }
    fn pointer(&self, f: &Fetch) -> Option<[u32; 2]> {
        let pc = f.block.pc;
        let a = if is_entry(pc) {
            entry_pointer(pc)
        } else if let [0x6c, l, h, ..] = f.bytes[..] {
            u16::from_le_bytes([l, h])
        } else {
            return None;
        };
        Some([a.into(), ((a & 0xff00) | (a.wrapping_add(1) & 255)).into()])
    }
    fn fetch(&self, pc: u64, b: Option<u32>) -> Option<Fetch> {
        let mut bytes = if is_entry(pc) {
            vec![0; 8]
        } else {
            self.0.window(real(pc), self.source(pc, b)?)
        };
        let mut l = lift_bytes(&bytes, pc, &self.1).ok()?;
        let op = bytes.first().copied();
        let resume = if op == Some(0) && pc <= 0xffff {
            l.block.exit.flow = relift_ir::Flow::Jump;
            Some(u64::from(real(pc).wrapping_add(2)))
        } else {
            None
        };
        bytes.truncate(usize::from(l.len));
        Some(Fetch {
            block: l.block,
            bytes,
            interrupt_return: op == Some(0x40),
            resume,
        })
    }
    fn byte(&self, a: u32, b: Option<u32>) -> Option<u8> {
        if a == 0 {
            return b
                .filter(|bank| *bank >= PIN_STATES)
                .map(|bank| pins(bank).0);
        }
        self.0.rom_byte(a as u16, b.map(mode))
    }
    fn write(&self, m: &mut Mapping, r: std::ops::RangeInclusive<u32>, v: Option<u32>) {
        if *r.start() > 1 {
            return;
        }
        let (mut d, mut p) = m
            .bank
            .map(pins)
            .map_or((None, None), |(d, p)| (Some(d), Some(p)));
        if r.contains(&0) {
            d = v.map(|x| x as u8);
        }
        if r.contains(&1) {
            p = v.map(|x| x as u8);
        }
        m.bank = match (d, p) {
            (Some(d), Some(p)) if !r.contains(&0) && m.bank.is_some_and(|b| b < PIN_STATES) => {
                Some((u32::from(d) << 3) | u32::from(p & 7))
            }
            (Some(d), Some(p)) => Some(packed(d, p)),
            _ => None,
        };
    }
    fn interrupt_frame(&self) -> Option<fn(Option<u32>, u32) -> bool> {
        Some(relift_cpu_mos6502::lift::interrupt_frame)
    }
    fn masked(&self, _: Mapping, r: &[Val]) -> u32 {
        u32::from(r[regs::FI.index()] == Val::K(1))
    }
}
/// Discover from loaded images and all live vector mappings.
#[must_use]
pub fn analyze(img: &Image, extra: &[u16], cfg: Config) -> Report {
    let mut roots = img.prg_roots().to_vec();
    roots.extend(cbm80_vectors(img));
    if img.has_kernal() {
        roots.extend((JUMP_TABLE.0..=JUMP_TABLE.1).step_by(3));
    }
    let cart = Cart(
        img,
        options(img.ultimax()),
        roots.into_iter().map(u64::from).collect(),
        cfg.states as u32,
    );
    let vectors = [Entry::Irq.addr(), Entry::Nmi.addr()];
    let r = mapped::discover(
        &cart,
        (
            Entry::Reset.addr(),
            Mapping {
                bank: Some(packed(0x2f, 0x37)),
                ..Mapping::default()
            },
        ),
        if cart.has_reset() { &vectors } else { &[] },
        &extra.iter().copied().map(u64::from).collect::<Vec<_>>(),
        Limits {
            steps: cfg.steps as u64,
        },
        mapped::Lifts::Retain,
    );
    let loc = |s: mapped::Site| Loc {
        src: s.source,
        addr: s.addr as u16,
    };
    Report {
        steps: r.steps as usize,
        truncated: r.truncated,
        vectors: r
            .tables
            .into_iter()
            .map(|(k, v)| (loc(k), v.into_iter().map(|x| x as u16).collect()))
            .collect(),
        sources: r.code.keys().map(|s| s.source).collect(),
        code: r.code.into_iter().map(|(k, v)| (loc(k), v)).collect(),
        all_modes: r.fanout.into_iter().map(|a| a as u16).collect(),
        returns: r.returns.into_iter().map(loc).collect(),
        unresolved: r
            .misses
            .into_iter()
            .map(|(k, v)| {
                (
                    loc(k),
                    v.into_iter()
                        .map(|m| match m {
                            mapped::Miss::Outside(a) => Miss::NoCode(a as u16),
                            mapped::Miss::Invalid => Miss::Unlifted,
                            mapped::Miss::Changed => Miss::SourceSwitch,
                            mapped::Miss::Computed => Miss::Computed,
                        })
                        .collect(),
                )
            })
            .collect(),
    }
}
