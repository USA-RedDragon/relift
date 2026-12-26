//! Lifting synthetic cartridges' code into units.

use std::collections::BTreeSet;

use relift_cpu_cp1610::{DBD, ENTRY};
use relift_intv::program::{self, Lifted, Unit};
use relift_intv_analyze::{Config, Image, Report, analyze};
use relift_intv_formats::map::{Layout, PFE, READ, Range};
use relift_ir::{Flow, Next};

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

fn mvi_at(p: u16, d: u16) -> Vec<u16> {
    vec![0x280 | (p << 3) | d]
}

fn movr(s: u16, d: u16) -> Vec<u16> {
    vec![0x080 | (s << 3) | d]
}

fn swap(r: u16) -> Vec<u16> {
    vec![0x040 | r]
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

fn cartridge() -> Cart {
    let mut c = Cart::new();
    c.header(0x5020, 0x5010, 0x03C0);
    let after = c.put(0x5010, &[107, u16::from(b'T'), 0]);
    c.put(after, &spin());
    c.put(
        0x5020,
        &code(&[
            mvii(0x5100, R0),
            mvo(R0, 0x100),
            swap(R0),
            mvo(R0, 0x101),
            jump(Some(R5), 0x5200),
            vec![0x0123, 0x0FFF],
            mvii(0x6A51, R0),
            mvo(R0, 0x6FFF),
            jump(None, 0x6000),
        ]),
    );
    c.put(0x5100, &code(&[mvii(1, R1), movr(R5, R7)]));
    c.put(
        0x5200,
        &code(&[mvi_at(R5, R0), mvi_at(R5, R1), movr(R5, R7)]),
    );
    c.page(6, 0, &[0x000]);
    c.page(6, 1, &code(&[sdbd(), mvii(0x34, R0), vec![0x12], spin()]));
    c
}

fn system() -> Vec<u16> {
    let mut sys = vec![0u16; 0x1000];
    sys[..3].copy_from_slice(&jump(None, 0x5020));
    let disp = code(&[mvii(0x1014, R5), mvii(0x100, R4), sdbd(), mvi_at(R4, R7)]);
    sys[4..4 + disp.len()].copy_from_slice(&disp);
    sys[0x14] = pulr(R7)[0];
    sys
}

fn text(u: &Unit) -> String {
    u.output.files.iter().map(|f| f.text.clone()).collect()
}

fn listed(u: &Unit, at: u64) -> bool {
    text(u).contains(&format!("{{ UINT64_C({at:#x}), "))
}

fn discovered(img: &Image) -> Report {
    let r = analyze(img, &[], Config::default());
    assert!(r.complete(), "{:?}", r.unresolved);
    r
}

fn entries_of(r: &Report) -> BTreeSet<u64> {
    let mut e: BTreeSet<u64> = r.entries.keys().copied().collect();
    e.extend(r.isrs.iter().map(|a| u64::from(*a)));
    e.extend(r.returns.iter().map(|a| u64::from(*a)));
    e.extend(r.header.after_title.map(u64::from));
    e.extend(r.instructions.keys().filter(|a| *a & DBD == 0).copied());
    e
}

fn assert_mapped(r: &Report, l: &Lifted) {
    for a in entries_of(r) {
        let u = if a & !0xFFFF == ENTRY {
            &l.entries
        } else {
            &l.code
        };
        assert!(listed(u, a), "{a:#x} has no code-map entry");
    }
}

fn assert_no_unresolved_jump(r: &Report, img: &Image) {
    let fe = relift_intv::frontend();
    for (&at, w) in &r.words {
        let bytes: Vec<u8> = w.iter().flat_map(|x| x.to_le_bytes()).collect();
        let b = relift_guest::Frontend::lift(&fe, &bytes, at).expect("lifts");
        let targets = match b.exit.next {
            Next::Const(t) => vec![t],
            Next::Select {
                taken, not_taken, ..
            } => vec![taken, not_taken],
            Next::Dynamic(_) => Vec::new(),
        };
        for t in targets {
            let ok = t & !0xFFFF == ENTRY
                || r.instructions.contains_key(&t)
                || (!img.has_system() && r.system.contains(&((t & 0xFFFF) as u16)))
                || r.unresolved.contains_key(&at);
            assert!(ok, "{at:#x} -> {t:#x} is not lifted and not reported");
        }
        if let Flow::Call { ret } = b.exit.flow {
            assert!(!r.instructions.contains_key(&ret) || r.returns.contains(&(ret as u16)));
        }
    }
}

#[test]
fn a_cartridge_with_an_isr_inline_arguments_and_a_page_flip_lifts_into_units() {
    let img = cartridge().image(None);
    let r = discovered(&img);
    let l = program::lift(&r.words, [0; 32]);
    assert!(l.unlifted.is_empty(), "{:?}", l.unlifted);
    assert_eq!(l.code.instructions, r.instructions.len());
    assert_eq!(l.entries.instructions, 2);
    assert_eq!(r.isrs.iter().copied().collect::<Vec<_>>(), vec![0x5100]);
    assert_eq!(r.header.after_title, Some(0x5013));
    assert_eq!(r.pages.iter().copied().collect::<Vec<_>>(), vec![(6, 1)]);
    assert!(r.returns.contains(&0x502C));
    assert!(!r.instructions.contains_key(&0x502A));
    assert!(r.instructions.contains_key(&(0x6001 | DBD)));
    let c = text(&l.code);
    for s in [
        "intv_5013",
        "intv_5020",
        "intv_5100",
        "intv_5200",
        "intv_6000",
    ] {
        assert!(c.contains(s), "{s}");
    }
    assert!(c.contains("rl_unit_intv_code"));
    assert!(text(&l.entries).contains("rl_unit_intv_entries"));
    assert_mapped(&r, &l);
    assert_no_unresolved_jump(&r, &img);
}

#[test]
fn the_system_image_entries_are_lifted_and_mapped() {
    let sys = system();
    let img = cartridge().image(Some(&sys));
    let r = discovered(&img);
    let l = program::lift(&r.words, [0; 32]);
    assert!(l.unlifted.is_empty(), "{:?}", l.unlifted);
    for a in [0x1000u64, 0x1004, 0x1014, 0x1009 | DBD, 0x5020, 0x5100] {
        assert!(r.instructions.contains_key(&a), "{a:#x}");
    }
    let entry_blocks = r
        .instructions
        .keys()
        .filter(|a| *a & !0xFFFF == ENTRY)
        .count();
    assert_eq!(l.code.instructions, r.instructions.len() - entry_blocks);
    for a in [ENTRY, ENTRY + 1] {
        assert!(listed(&l.entries, a), "{a:#x}");
    }
    assert!(text(&l.code).contains("intv_1000"));
    assert_mapped(&r, &l);
    assert_no_unresolved_jump(&r, &img);
}

#[test]
fn the_same_input_lifts_to_the_same_units() {
    let sys = system();
    for s in [None, Some(sys.as_slice())] {
        let img = cartridge().image(s);
        let a = program::lift(&discovered(&img).words, [7; 32]);
        let b = program::lift(&discovered(&img).words, [7; 32]);
        for (x, y) in [(&a.code, &b.code), (&a.entries, &b.entries)] {
            let fx: Vec<(&str, &str)> = x
                .output
                .files
                .iter()
                .map(|f| (f.name.as_str(), f.text.as_str()))
                .collect();
            let fy: Vec<(&str, &str)> = y
                .output
                .files
                .iter()
                .map(|f| (f.name.as_str(), f.text.as_str()))
                .collect();
            assert_eq!(fx, fy);
        }
    }
}
