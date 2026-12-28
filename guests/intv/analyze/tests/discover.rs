//! Discovery on synthetic CP1610 programs assembled here.

use relift_intv_analyze::{Config, Image, Miss, Report, Seed, analyze as discover};
use relift_intv_formats::map::{BANKSW, Layout, PFE, READ, Range, WRITE};

const R0: u16 = 0;
const R1: u16 = 1;
const R4: u16 = 4;
const R5: u16 = 5;
const R7: u16 = 7;

fn mvii(imm: u16, d: u16) -> Vec<u16> {
    vec![0x2B8 | d, imm]
}

fn mvo(s: u16, addr: u16) -> Vec<u16> {
    vec![0x240 | s, addr]
}

fn mvi(addr: u16, d: u16) -> Vec<u16> {
    vec![0x280 | d, addr]
}

fn mvi_at(p: u16, d: u16) -> Vec<u16> {
    vec![0x280 | (p << 3) | d]
}

fn movr(s: u16, d: u16) -> Vec<u16> {
    vec![0x080 | (s << 3) | d]
}

fn addr(s: u16, d: u16) -> Vec<u16> {
    vec![0x0C0 | (s << 3) | d]
}

fn swap(r: u16) -> Vec<u16> {
    vec![0x040 | r]
}

fn pshr(r: u16) -> Vec<u16> {
    vec![0x270 | r]
}

fn pulr(r: u16) -> Vec<u16> {
    vec![0x2B0 | r]
}

fn sdbd() -> Vec<u16> {
    vec![0x001]
}

fn jump(link: Option<u16>, to: u16) -> Vec<u16> {
    let rr = match link {
        Some(r) => r - 4,
        None => 3,
    };
    vec![0x004, (rr << 8) | ((to >> 10) << 2), to & 0x3FF]
}

fn spin() -> Vec<u16> {
    vec![0x220, 1]
}

fn code(parts: &[Vec<u16>]) -> Vec<u16> {
    parts.concat()
}

struct Cart {
    layout: Layout,
}

impl Cart {
    fn new() -> Cart {
        let mut layout = Layout::default();
        layout.grant(
            Range {
                lo: 0x5000,
                hi: 0x5FFF,
            },
            READ,
        );
        layout.grant(
            Range {
                lo: 0x0200,
                hi: 0x02FF,
            },
            0,
        );
        Cart { layout }
    }

    fn put(&mut self, at: u16, words: &[u16]) -> u16 {
        self.layout.load(u32::from(at), words);
        at + words.len() as u16
    }

    fn header(&mut self, start: u16, title: u16, flags: u16) {
        let b = |a: u16| [a & 0xFF, a >> 8];
        let mut h = Vec::new();
        for a in [0x500D, 0x500D, start, 0x500D, 0x500D, title] {
            h.extend_from_slice(&b(a));
        }
        h.push(flags);
        h.push(0);
        self.put(0x5000, &h);
    }

    fn page(&mut self, chap: u8, page: u8, words: &[u16]) {
        let at = 0x40000 + (u32::from(chap) << 16 >> 3) + (u32::from(page) << 12);
        self.layout.load(at, words);
        let base = usize::from(chap) << 4;
        self.layout.flip[base | usize::from(page)] = ((at >> 8) as u16 & 0xFFF0) | u16::from(READ);
        for f in &mut self.layout.flip[base..base + 16] {
            *f |= PFE;
        }
        let page0 = self.layout.flip[base];
        for i in 0..16 {
            self.layout.mmap[base + i] = (page0 & 0xFFF0) + i as u16;
            self.layout.perm[base + i] = (page0 & 7) as u8;
        }
    }

    fn image(&self, system: Option<&[u16]>) -> Image {
        Image::new(system, &self.layout)
    }
}

fn run(img: &Image) -> Report {
    analyze(img, &[], Config::default())
}

fn misses(r: &Report, at: u16) -> Option<Vec<Miss>> {
    r.unresolved
        .get(&u64::from(at))
        .map(|s| s.iter().copied().collect())
}

fn has(r: &Report, at: u16) -> bool {
    r.instructions.contains_key(&u64::from(at))
}

#[test]
fn the_header_start_address_is_a_root() {
    let mut c = Cart::new();
    c.header(0x5020, 0x5010, 0);
    c.put(0x5010, &[107, u16::from(b'T'), 0]);
    c.put(0x5020, &code(&[vec![0x002], spin()]));
    let r = run(&c.image(None));
    assert!(r.complete(), "{:?}", r.unresolved);
    assert_eq!(r.header.start, Some(0x5020));
    assert_eq!(r.entries.get(&0x5020), Some(&Seed::Start));
    assert_eq!(
        r.instructions.keys().copied().collect::<Vec<_>>(),
        vec![0x5020, 0x5021]
    );
}

#[test]
fn the_code_after_the_title_is_a_root_only_when_the_flag_asks() {
    for flags in [0x03C0u16, 0x0340] {
        let mut c = Cart::new();
        c.header(0x5030, 0x5010, flags);
        let after = c.put(0x5010, &[107, u16::from(b'H'), u16::from(b'i'), 0]);
        c.put(after, &spin());
        c.put(0x5030, &spin());
        let r = run(&c.image(None));
        assert!(r.complete(), "{:?}", r.unresolved);
        assert!(has(&r, 0x5030));
        if flags & 0x80 != 0 {
            assert_eq!(r.header.after_title, Some(0x5014));
            assert_eq!(r.entries.get(&0x5014), Some(&Seed::AfterTitle));
            assert!(has(&r, 0x5014));
        } else {
            assert_eq!(r.header.after_title, None);
            assert!(!has(&r, 0x5014));
        }
    }
}

#[test]
fn an_isr_written_with_mvo_swap_mvo_is_seeded() {
    let mut c = Cart::new();
    c.header(0x5020, 0x5010, 0);
    c.put(
        0x5020,
        &code(&[
            mvii(0x5100, R0),
            mvo(R0, 0x100),
            swap(R0),
            mvo(R0, 0x101),
            spin(),
        ]),
    );
    c.put(0x5100, &code(&[mvii(1, R1), movr(R5, R7)]));
    let r = run(&c.image(None));
    assert_eq!(r.isrs.iter().copied().collect::<Vec<_>>(), vec![0x5100]);
    assert_eq!(r.entries.get(&0x5100), Some(&Seed::Isr));
    assert!(has(&r, 0x5102), "{:?}", r.instructions);
    assert!(r.complete(), "{:?}", r.unresolved);
    assert!(r.system.contains(&0x1014));
}

#[test]
fn the_system_entries_dispatch_to_the_isr_only_with_a_system_image() {
    let mut sys = vec![0u16; 0x1000];
    let reset = jump(None, 0x5020);
    sys[..3].copy_from_slice(&reset);
    let disp = code(&[mvii(0x1014, R5), mvii(0x100, R4), sdbd(), mvi_at(R4, R7)]);
    sys[4..4 + disp.len()].copy_from_slice(&disp);
    sys[0x14] = pulr(R7)[0];
    let mut c = Cart::new();
    c.header(0x5020, 0x5010, 0);
    c.put(
        0x5020,
        &code(&[
            mvii(0x5100, R0),
            mvo(R0, 0x100),
            swap(R0),
            mvo(R0, 0x101),
            spin(),
        ]),
    );
    c.put(0x5100, &movr(R5, R7));
    let r = run(&c.image(Some(&sys)));
    assert!(r.complete(), "{:?}", r.unresolved);
    for a in [0x1000, 0x1004, 0x1014, 0x5020, 0x5100] {
        assert!(has(&r, a), "{a:04x} {:?}", r.instructions);
    }
    assert!(!r.resumes.is_empty());
    let r = run(&c.image(None));
    assert!(
        r.entries
            .values()
            .all(|s| !matches!(s, Seed::Reset | Seed::Interrupt))
    );
    assert!(!has(&r, 0x1000));
    assert!(!has(&r, 0x1004));
    assert_eq!(r.entries.get(&0x5100), Some(&Seed::Isr));
}

#[test]
fn inline_arguments_after_jsr_r5_are_skipped() {
    let mut c = Cart::new();
    c.header(0x5020, 0x5010, 0);
    c.put(
        0x5020,
        &code(&[
            jump(Some(R5), 0x5200),
            vec![0x0123, 0x0FFF],
            jump(Some(R5), 0x5210),
            vec![0x0004],
            spin(),
        ]),
    );
    c.put(
        0x5200,
        &code(&[mvi_at(R5, R0), mvi_at(R5, R1), movr(R5, R7)]),
    );
    c.put(0x5210, &code(&[mvi_at(R5, R0), pshr(R5), pulr(R7)]));
    let r = run(&c.image(None));
    assert!(r.complete(), "{:?}", r.unresolved);
    assert!(!has(&r, 0x5023));
    assert!(!has(&r, 0x5024));
    assert!(has(&r, 0x5025));
    assert!(!has(&r, 0x5028));
    assert!(has(&r, 0x5029));
    assert!(r.returns.contains(&0x5025));
}

#[test]
fn inline_arguments_never_consumed_knowably_are_reported() {
    let mut c = Cart::new();
    c.header(0x5020, 0x5010, 0);
    c.put(
        0x5020,
        &code(&[jump(Some(R5), 0x5200), vec![0x0123], spin()]),
    );
    c.put(0x5200, &code(&[mvi(0x0200, R5), movr(R5, R7)]));
    let r = run(&c.image(None));
    assert!(!r.complete());
    assert!(!has(&r, 0x5023));
    let m = misses(&r, 0x5202).unwrap_or_default();
    assert!(
        m.contains(&Miss::Return) || m.contains(&Miss::Computed),
        "{:?}",
        r.unresolved
    );
}

#[test]
fn a_jump_table_with_a_known_index_is_followed_and_an_unknown_one_reported() {
    let mut c = Cart::new();
    c.header(0x5020, 0x5010, 0);
    c.put(
        0x5020,
        &code(&[mvii(1, R0), mvii(0x5100, R1), addr(R0, R1), mvi_at(R1, R7)]),
    );
    c.put(0x5100, &[0x5300, 0x5310]);
    c.put(0x5310, &spin());
    c.put(
        0x5300,
        &code(&[
            mvi(0x0200, R0),
            mvii(0x5100, R1),
            addr(R0, R1),
            mvi_at(R1, R7),
        ]),
    );
    let r = run(&c.image(None));
    assert!(has(&r, 0x5310));
    assert!(!has(&r, 0x5300));
    assert!(r.complete(), "{:?}", r.unresolved);
    let r = analyze(&c.image(None), &[0x5300], Config::default());
    assert_eq!(misses(&r, 0x5305), Some(vec![Miss::Computed]));
}

#[test]
fn a_constant_page_flip_is_followed() {
    let mut c = Cart::new();
    c.header(0x5020, 0x5010, 0);
    c.put(
        0x5020,
        &code(&[mvii(0x6A51, R0), mvo(R0, 0x6FFF), jump(None, 0x6000)]),
    );
    c.page(6, 0, &[0x000]);
    c.page(6, 1, &spin());
    let r = run(&c.image(None));
    assert!(r.complete(), "{:?}", r.unresolved);
    assert_eq!(r.words.get(&0x6000), Some(&vec![0x220, 1]));
    assert_eq!(r.pages.iter().copied().collect::<Vec<_>>(), vec![(6, 1)]);
}

#[test]
fn an_unknown_page_flip_is_a_miss() {
    let mut c = Cart::new();
    c.header(0x5020, 0x5010, 0);
    c.put(
        0x5020,
        &code(&[mvi(0x0200, R0), mvo(R0, 0x6FFF), jump(None, 0x6000)]),
    );
    c.page(6, 0, &spin());
    c.page(6, 1, &spin());
    let r = run(&c.image(None));
    assert_eq!(misses(&r, 0x5022), Some(vec![Miss::Flip(6)]));
    assert_eq!(misses(&r, 0x5024), Some(vec![Miss::Page(0x6000)]));
    assert!(!has(&r, 0x6000));
}

#[test]
fn an_intellicart_bank_is_followed_when_known_and_reported_when_not() {
    let mut c = Cart::new();
    c.layout.grant(
        Range {
            lo: 0x6000,
            hi: 0x67FF,
        },
        READ | BANKSW,
    );
    c.layout.grant(
        Range {
            lo: 0x0200,
            hi: 0x02FF,
        },
        WRITE,
    );
    c.header(0x5020, 0x5010, 0);
    c.put(
        0x5020,
        &code(&[mvii(0x80, R0), mvo(R0, 0x46), jump(None, 0x6010)]),
    );
    c.layout.load(0x8010, &spin());
    let r = run(&c.image(None));
    assert!(r.complete(), "{:?}", r.unresolved);
    assert_eq!(r.banks.iter().copied().collect::<Vec<_>>(), vec![(6, 0x80)]);
    let mut c2 = Cart::new();
    c2.layout = c.layout.clone();
    c2.put(0x5020, &code(&[jump(None, 0x6010)]));
    c2.put(0x5030, &code(&[mvi(0x0200, R0), mvo(R0, 0x46), spin()]));
    let r = analyze(&c2.image(None), &[0x5030], Config::default());
    assert_eq!(misses(&r, 0x5020), Some(vec![Miss::Banked(0x6010)]));
    assert_eq!(misses(&r, 0x5032), Some(vec![Miss::Switch(6)]));
}

#[test]
fn isr_discovery_spends_the_remaining_step_budget() {
    let mut c = Cart::new();
    c.header(0x5020, 0x5010, 0);
    c.put(
        0x5020,
        &code(&[
            mvii(0x5100, R0),
            mvo(R0, 0x100),
            swap(R0),
            mvo(R0, 0x101),
            spin(),
        ]),
    );
    c.put(0x5100, &code(&[mvii(1, R1), movr(R5, R7)]));
    let img = c.image(None);
    let cfg = Config {
        states: 0,
        steps: 7,
    };
    let full = analyze(&img, &[], cfg);
    assert_eq!(full.steps, 7);
    assert!(!full.truncated);
    assert!(has(&full, 0x5102));
    let short = analyze(&img, &[], Config { steps: 6, ..cfg });
    assert_eq!(short.steps, 6);
    assert!(short.truncated);
    assert!(has(&short, 0x5100));
    assert!(!has(&short, 0x5102));
}

fn analyze(img: &Image, extra: &[u16], config: Config) -> Report {
    relift_discover::engine::agenda::check_order(
        || discover(img, extra, config),
        |a, b| {
            assert_eq!(a.instructions, b.instructions);
            assert_eq!(a.unresolved, b.unresolved);
        },
    )
}
