//! Map the CPU bus, vectors and transfer diagnostics to shared discovery.
use super::*;

use relift_discover::{
    arch::{Arch, Insn},
    engine::{
        Limits,
        mapped::{self, Fetch, Map, Mapping},
    },
    val::Val,
};
use std::rc::Rc;
struct Cart<'a>(&'a Image, Options, u32, &'a [u64]);
/// Extra abstract register for the external page latch.
const LATCH: usize = regs::DECLS.len();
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
        (pc <= 0xfff).then_some(pc as u32)
    }
    fn code(&self, a: u32) -> bool {
        u16::try_from(a).is_ok_and(|a| self.0.byte(a, Some(0)).is_some())
    }
    fn rom(&self, a: u32, n: u8) -> Option<u32> {
        (n == 1 && a <= 0xfff)
            .then(|| self.0.byte(a as u16, None))
            .flatten()
            .map(u32::from)
    }
    fn ram(&self, a: u32) -> Option<u32> {
        (regs::RAM..regs::RAM + 64)
            .contains(&u64::from(a))
            .then_some(a)
    }
    fn entry(&self) -> Vec<Val> {
        let mut r = self.asynchronous();
        for reg in [regs::P1, regs::P2] {
            r[reg.index()] = Val::K(255);
        }
        for reg in [
            regs::SP,
            regs::BS,
            regs::IIP,
            regs::XIE,
            regs::TIE,
            regs::F0,
            regs::F1,
        ] {
            r[reg.index()] = Val::K(0);
        }
        r[LATCH] = Val::K(0);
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
    fn source(&self, pc: u64, b: Option<u32>) -> Option<u32> {
        self.0
            .source(u16::try_from(pc).ok()?, b.map(|v| v as usize))
            .map(u32::from)
    }
    fn window(&self, pc: u64) -> bool {
        (0x400..0x1000).contains(&pc)
    }
    fn banks(&self) -> u32 {
        self.0.pages() as u32
    }
    fn fetch(&self, pc: u64, b: Option<u32>) -> Option<Fetch> {
        let mut bytes = self.0.window(pc as u16, b.map(|v| v as usize));
        let l = lift_bytes(&bytes, pc, &self.1).ok()?;
        bytes.truncate(usize::from(l.len));
        Some(Fetch {
            block: l.block,
            interrupt_return: bytes.first() == Some(&0x93),
            bytes,
            resume: None,
        })
    }
    fn byte(&self, a: u32, b: Option<u32>) -> Option<u8> {
        self.0.byte(u16::try_from(a).ok()?, b.map(|v| v as usize))
    }
    fn write(&self, _: &mut Mapping, _: std::ops::RangeInclusive<u32>, _: Option<u32>) {}
    fn reset_roots(&self) -> &[u64] {
        self.3
    }
    fn asynchronous(&self) -> Vec<Val> {
        let mut r = vec![Val::Top; LATCH + 1];
        r[regs::MB.index()] = Val::K(0);
        r
    }
    fn address_latch(&self, r: &[Val]) -> Option<u32> {
        r[regs::MB.index()].k()
    }
    fn observes_stores(&self) -> bool {
        self.0.board == relift_odyssey2_formats::Board::Latch16k
    }
    fn forget_selector(&self, r: &mut [Val]) {
        r[regs::P1.index()] = Val::Top;
        r[LATCH] = Val::Top;
    }
    fn select(
        &self,
        m: &mut Mapping,
        b: &relift_ir::Block,
        r: &mut [Val],
        stores: &[(std::ops::RangeInclusive<u32>, Option<u32>)],
    ) -> bool {
        let byte = |v: &Val| {
            if let Val::K(k) = v {
                Some(*k as u8)
            } else {
                None
            }
        };
        let p = byte(&r[regs::P1.index()]);
        let mut written = b
            .insts
            .iter()
            .any(|i| matches!(i.op, Op::Set(reg,_) if reg==regs::P1));
        let base = regs::XRAM as u32;
        for (a, v) in stores {
            if *a.start() <= base + 255 && *a.end() >= base + 128 && p.is_none_or(|x| x & 16 == 0) {
                written = true;
                r[LATCH] = if p.is_some() {
                    v.map_or(Val::Top, Val::K)
                } else {
                    Val::Top
                };
            }
        }
        if written {
            m.bank = self.0.page(p, byte(&r[LATCH])).map(|x| x as u32);
        }
        written
    }
    fn redispatch(&self) -> bool {
        true
    }
    /// A one-byte fallthrough may read the page of the next PC (MOVP).
    fn linear_page(&self) -> u64 {
        256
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
    fn masked(&self, _: Mapping, r: &[Val]) -> u32 {
        if r[regs::IIP.index()] == Val::K(1) {
            3
        } else {
            u32::from(r[regs::XIE.index()] == Val::K(0))
                | (2 * u32::from(r[regs::TIE.index()] == Val::K(0)))
        }
    }
}
/// Discover reset, cartridge and extra roots with the shared mapped worklist.
#[must_use]
pub fn analyze(img: &Image, extra: &[u16], cfg: Config) -> Report {
    let roots: Vec<_> = extra.iter().copied().map(u64::from).collect();
    let r = mapped::discover(
        &Cart(
            img,
            options(),
            cfg.states.try_into().unwrap_or(u32::MAX),
            &roots,
        ),
        (
            u64::from(RESET),
            Mapping {
                bank: img.page(Some(0xff), Some(0)).map(|v| v as u32),
                ..Mapping::default()
            },
        ),
        &[u64::from(EXTERNAL), u64::from(TIMER)],
        &[],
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
        code: r.code.into_iter().map(|(k, v)| (loc(k), v)).collect(),
        pages: r.banks.into_iter().map(|x| x as usize).collect(),
        all_pages: r.fanout.into_iter().map(|x| x as u16).collect(),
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
    report
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn linear_lifts_match_the_frontend_at_each_address() {
        let opts = options();
        let img = Image::new(None, &[], relift_odyssey2_formats::Board::Standard);
        let size = Cart(&img, options(), 0, &[]).linear_page();
        assert_eq!(size, 256);
        let mut checked = 0;
        for byte in 0..=255u8 {
            for page in (0..0x1000u64).step_by(256) {
                let Ok(l) = lift_bytes(&[byte], page, &opts) else {
                    continue;
                };
                let mut f = Fetch {
                    bytes: vec![byte],
                    block: l.block,
                    interrupt_return: false,
                    resume: None,
                };
                if !f.relocate(page + 1, size) {
                    continue;
                }
                for pc in page + 1..page + 255 {
                    assert!(f.relocate(pc, size));
                    assert_eq!(
                        f.block,
                        lift_bytes(&[byte], pc, &opts).unwrap().block,
                        "{byte:x} {pc:x}"
                    );
                    checked += 1;
                }
                assert!(!f.relocate(page + 255, size));
                assert!(!f.relocate(page + 256, size));
            }
        }
        assert_eq!(checked, 654_304);
    }
}
