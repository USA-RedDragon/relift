//! Map the CPU bus, vectors and transfer diagnostics to shared discovery.
use super::*;
use relift_cpu_f8::regs;
use relift_discover::{
    arch::{Arch, Insn},
    engine::{
        Limits,
        mapped::{self, Fetch, Map, Mapping},
    },
    val::Val,
};
use std::rc::Rc;
struct Cart<'a>(&'a Image, Options, u32);
impl Arch for Cart<'_> {
    fn aw(&self) -> u32 {
        32
    }
    fn big(&self) -> bool {
        false
    }
    fn sp(&self) -> u16 {
        regs::PC1.index() as u16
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
        u16::try_from(a).is_ok_and(|a| self.0.fixed(a).is_some() || self.0.banked(a))
    }
    fn rom(&self, a: u32, n: u8) -> Option<u32> {
        (n == 1 && a <= 0xffff)
            .then(|| self.0.byte(a as u16, None))
            .flatten()
            .map(u32::from)
    }
    fn ram(&self, a: u32) -> Option<u32> {
        (regs::SCRATCH..regs::SCRATCH + 64)
            .contains(&u64::from(a))
            .then_some(a)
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
impl Map for Cart<'_> {
    fn source(&self, pc: u64, b: Option<u32>) -> Option<u32> {
        self.0
            .source(u16::try_from(pc).ok()?, b.map(|v| v as u8))
            .map(u32::from)
    }
    fn window(&self, pc: u64) -> bool {
        self.0.banked(pc as u16)
    }
    fn banks(&self) -> u32 {
        self.0.banks() as u32
    }
    fn fetch(&self, pc: u64, b: Option<u32>) -> Option<Fetch> {
        let mut bytes = self.0.window_in(pc as u16, b.map(|v| v as u8));
        let l = lift_bytes(&bytes, pc, &self.1).ok()?;
        bytes.truncate(usize::from(l.len));
        Some(Fetch {
            bytes,
            block: l.block,
            interrupt_return: false,
            resume: None,
        })
    }
    fn byte(&self, a: u32, b: Option<u32>) -> Option<u8> {
        self.0.byte(u16::try_from(a).ok()?, b.map(|v| v as u8))
    }
    fn write(&self, m: &mut Mapping, a: std::ops::RangeInclusive<u32>, v: Option<u32>) {
        if self.0.board == Board::Multi && a.contains(&BANK_REGISTER.into()) {
            m.bank = v.map(|x| x & 63)
        }
    }
    fn redispatch(&self) -> bool {
        self.0.board == Board::Multi
    }
    fn bank_register(&self) -> Option<u32> {
        (self.0.board == Board::Multi).then_some(BANK_REGISTER.into())
    }
    fn vector_ports(&self) -> Option<[u32; 2]> {
        matches!(self.0.board, Board::Ram3853 | Board::Multi)
            .then(|| [VECTOR_HI_PORT, VECTOR_LO_PORT].map(|p| regs::PORT as u32 + u32::from(p)))
    }
    fn bank_independent_lift(&self) -> bool {
        true
    }
    fn continuation_roots(&self) -> bool {
        true
    }
    fn distinct_states(&self) -> u32 {
        self.2
    }
    fn reset_roots(&self) -> &[u64] {
        &[CART_ENTRY as u64]
    }
    fn masked(&self, _: Mapping, r: &[Val]) -> u32 {
        u32::from(r[regs::ICB.index()] == Val::K(0))
    }
}
/// Discover reset, cartridge and extra roots with the shared mapped worklist.
#[must_use]
pub fn analyze(img: &Image, extra: &[u16], cfg: Config) -> Report {
    let roots: Vec<_> = extra.iter().copied().map(u64::from).collect();
    let r = mapped::discover(
        &Cart(
            img,
            options(img.board),
            cfg.states.try_into().unwrap_or(u32::MAX),
        ),
        (
            u64::from(RESET),
            Mapping {
                bank: Some(0),
                ..Mapping::default()
            },
        ),
        &[],
        &roots,
        Limits {
            steps: cfg.steps as u64,
        },
        mapped::Lifts::Stream,
    );
    let loc = |s: mapped::Site| Loc {
        src: s.source as u16,
        addr: s.addr as u16,
    };
    let mut report = Report {
        switches: r.switches.into_iter().map(loc).collect(),
        vectors: r.vectors.into_iter().map(|v| v as u16).collect(),
        code: r.code.into_iter().map(|(k, v)| (loc(k), v)).collect(),
        banks: r.banks.into_iter().map(|x| x as u16).collect(),
        all_banks: r.fanout.into_iter().map(|x| x as u16).collect(),
        returns: r.returns.into_iter().map(|s| s.addr as u16).collect(),
        steps: r.steps as usize,
        truncated: r.truncated,
        ..Report::default()
    };
    for (guess, misses) in [(false, r.misses), (true, r.guessed)] {
        for (k, v) in misses {
            for m in v {
                report.miss(
                    loc(k),
                    match m {
                        mapped::Miss::Outside(a) => Miss::NoCode(a as u16),
                        mapped::Miss::Invalid => Miss::Unlifted,
                        mapped::Miss::Computed | mapped::Miss::Changed => Miss::Computed,
                    },
                    guess,
                );
            }
        }
    }
    for (k, g) in r.unknown_vectors {
        report.miss(loc(k), Miss::Vector, g);
    }
    report
}
