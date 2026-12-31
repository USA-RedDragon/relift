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
use std::cell::RefCell;
use std::rc::Rc;

struct Cart<'a> {
    image: &'a Image,
    options: Options,
    jumps: RefCell<BTreeSet<u16>>,
    scoped: bool,
    incoming: RefCell<super::tables::Incoming>,
}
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
        a >= u32::from(WINDOW)
    }
    fn rom(&self, a: u32, n: u8) -> Option<u32> {
        (n == 1)
            .then(|| self.image.byte(a as u16, None))
            .flatten()
            .map(u32::from)
    }
    fn ram(&self, a: u32) -> Option<u32> {
        (a < RAM_LEN as u32).then_some(a)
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
        WINDOW.into()
    }
}
impl Map for Cart<'_> {
    fn source(&self, pc: u64, b: Option<u32>) -> Option<u32> {
        if is_entry(pc) {
            Some(RAM_SOURCE)
        } else {
            self.image.source(real(pc), b.map(|v| v as u8))
        }
    }
    fn window(&self, pc: u64) -> bool {
        !is_entry(pc) && (WINDOW..FIXED).contains(&real(pc))
    }
    fn banks(&self) -> u32 {
        self.image.banks() as u32
    }
    fn fetch(&self, pc: u64, b: Option<u32>) -> Option<Fetch> {
        let mut bytes = if is_entry(pc) {
            vec![0; 8]
        } else {
            self.image.window(real(pc), b.map(|v| v as u8))
        };
        let l = lift_bytes(&bytes, pc, &self.options).ok()?;
        let op = bytes.first().copied();
        bytes.truncate(usize::from(l.len));
        Some(Fetch {
            block: l.block,
            interrupt_return: op == Some(0x40),
            resume: match bytes.as_slice() {
                [0, ..] if pc <= 0xffff => Some(u64::from(real(pc).wrapping_add(2))),
                [0x20, _, hi] if *hi < 0x20 => Some(u64::from(real(pc).wrapping_add(3))),
                _ => None,
            },
            bytes,
        })
    }
    fn byte(&self, a: u32, b: Option<u32>) -> Option<u8> {
        self.image.byte(a as u16, b.map(|v| v as u8))
    }
    fn write(&self, m: &mut Mapping, a: std::ops::RangeInclusive<u32>, v: Option<u32>) {
        if v == Some(0x4C) && a.start() == a.end() && *a.start() <= 0x1FFD {
            self.jumps.borrow_mut().insert(*a.start() as u16);
        }
        if a.contains(&SYS.into()) {
            let v = v.filter(|_| a.start() == a.end());
            m.bank = v.map(|x| self.image.bank_of(x as u8).into());
            m.masked = if v.is_some_and(|x| x & 1 == 0) { 2 } else { 0 }
        }
    }
    fn observe_edge(&self, from: mapped::Site, pc: u64) {
        if (u64::from(FIXED)..=u64::from(u16::MAX)).contains(&pc) {
            self.incoming.borrow_mut().observe(from.addr, pc as u16);
        }
    }
    fn table_roots(&self, report: &mapped::Report) -> Vec<mapped::TableRoots> {
        super::tables::roots(
            self.image,
            report,
            &self.jumps.borrow(),
            &mut self.incoming.borrow_mut(),
            |pc, bank| self.fetch(pc, bank).is_some(),
        )
    }
    fn scoped_returns(&self) -> bool {
        self.scoped
    }
    fn continuation_roots(&self) -> bool {
        self.scoped
    }
    fn redispatch(&self) -> bool {
        true
    }
    fn bank_register(&self) -> Option<u32> {
        Some(SYS.into())
    }
    fn masked(&self, m: Mapping, r: &[Val]) -> u32 {
        m.masked | u32::from(r[regs::FI.index()] == Val::K(1))
    }
}
/// Discover from all vectors and optional roots under an unknown bank.
#[must_use]
pub fn analyze(img: &Image, extra: &[u16], cfg: Config) -> Report {
    let run = |scoped, steps: usize, flags| {
        let cart = Cart {
            image: img,
            options: options(),
            jumps: RefCell::default(),
            scoped,
            incoming: RefCell::new(super::tables::Incoming::new(flags)),
        };
        let result = mapped::discover(
            &cart,
            (
                Entry::Reset.addr(),
                Mapping {
                    bank: Some(0),
                    masked: 2,
                    handler: None,
                },
            ),
            &[Entry::Irq.addr(), Entry::Nmi.addr()],
            &extra.iter().map(|x| u64::from(*x)).collect::<Vec<_>>(),
            Limits {
                steps: steps as u64,
            },
            mapped::Lifts::Stream,
        );
        (
            result,
            cart.jumps.into_inner(),
            cart.incoming.into_inner().valid(),
        )
    };
    let walk = |scoped, steps| {
        let (result, jumps, valid) = run(scoped, steps, true);
        if valid {
            return (result, jumps);
        }
        let spent = result.steps;
        drop(result);
        let (mut clean, jumps, _) = run(scoped, steps.saturating_sub(spent as usize), false);
        clean.steps += spent;
        (clean, jumps)
    };
    let budget = img.banks().saturating_mul(BANK * 6);
    let (mut r, mut jumps) = walk(true, cfg.steps.min(budget));
    let ambient_returns = r.truncated && budget < cfg.steps;
    if ambient_returns {
        drop(r);
        (r, jumps) = walk(false, cfg.steps - budget);
    }
    let loc = |s: mapped::Site| Loc {
        src: s.source,
        addr: s.addr as u16,
    };
    for (site, misses) in r.guessed {
        r.misses.entry(site).or_default().extend(misses);
    }
    let mut report = Report {
        switches: r.switches.into_iter().map(loc).collect(),
        ambient_returns,
        steps: r.steps as usize + if ambient_returns { budget } else { 0 },
        truncated: r.truncated,
        code: r.code.into_iter().map(|(k, v)| (loc(k), v)).collect(),
        banks: r.banks,
        all_banks: r.fanout.into_iter().map(|a| a as u16).collect(),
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
                            mapped::Miss::Changed => Miss::WindowSwitch,
                            mapped::Miss::Computed => Miss::Computed,
                        })
                        .collect(),
                )
            })
            .collect(),
    };
    super::install_jumps(&mut report, &jumps);
    report
}
