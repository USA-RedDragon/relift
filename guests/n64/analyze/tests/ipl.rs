//! Discovery over a synthetic 64DD IPL: MIPS words assembled here. The boot
//! code at `0x40` loads the main code from `0x06001000` by PI DMA and jumps
//! to it. No retail data.

mod order;
use relift_n64_analyze::{Boot, Options, Origin, SegmentOrigin, Source, analyze_dd};
use relift_n64_formats::synth;
use relift_n64_formats::{Cic, Disk};

const T0: u32 = 8;
const T1: u32 = 9;
const T2: u32 = 10;
const SP: u32 = 29;
const RA: u32 = 31;
const NOP: u32 = 0;
const MAIN: u32 = 0x8010_0000;
const MAIN_LEN: u32 = 0x400;

fn i(op: u32, rs: u32, rt: u32, imm: u16) -> u32 {
    op << 26 | rs << 21 | rt << 16 | u32::from(imm)
}
fn lui(rt: u32, v: u16) -> u32 {
    i(0x0F, 0, rt, v)
}
fn ori(rt: u32, rs: u32, v: u16) -> u32 {
    i(0x0D, rs, rt, v)
}
fn addiu(rt: u32, rs: u32, v: i16) -> u32 {
    i(0x09, rs, rt, v as u16)
}
fn lw(rt: u32, off: i16, base: u32) -> u32 {
    i(0x23, base, rt, off as u16)
}
fn sw(rt: u32, off: i16, base: u32) -> u32 {
    i(0x2B, base, rt, off as u16)
}
fn jal(t: u32) -> u32 {
    3 << 26 | (t >> 2 & 0x03FF_FFFF)
}
fn jr(rs: u32) -> u32 {
    rs << 21 | 8
}

/// Functions linked at `base` that call each other, each with a frame, a
/// filler of varying length, a call to the next one and a return.
fn overlay(base: u32, n: usize) -> Vec<u32> {
    let fill = |k: usize| ((k * k * 7 + k * 3 + 5) % 13) as u32;
    let mut starts = Vec::new();
    let mut at = 0u32;
    for k in 0..n {
        starts.push(base + at);
        at += 4 * (7 + fill(k));
    }
    let mut out = Vec::new();
    for k in 0..n {
        let next = starts[(k + 1) % n];
        out.extend([addiu(SP, SP, -24), sw(RA, 20, SP)]);
        for f in 0..fill(k) {
            out.push(addiu(T0, T0, f as i16 + 1));
        }
        out.extend([jal(next), NOP, lw(RA, 20, SP), jr(RA), addiu(SP, SP, 24)]);
    }
    out
}

/// A 64 KiB IPL: boot code at `0x40` that DMAs `MAIN_LEN` bytes from
/// `0x06001000` to `MAIN` and jumps there, and the main code at `0x1000`.
fn ipl() -> Vec<u8> {
    let boot = [
        lui(T0, 0xA460),
        lui(T1, 0x0010),
        sw(T1, 0, T0),
        lui(T1, 0x0600),
        ori(T1, T1, 0x1000),
        sw(T1, 4, T0),
        ori(T1, 0, (MAIN_LEN - 1) as u16),
        sw(T1, 0xC, T0),
        lui(T2, (MAIN >> 16) as u16),
        jr(T2),
        NOP,
    ];
    let mut out = vec![0u8; 0x1_0000];
    for (k, w) in boot.iter().enumerate() {
        out[0x40 + 4 * k..0x44 + 4 * k].copy_from_slice(&w.to_be_bytes());
    }
    for (k, w) in overlay(MAIN, 6).iter().enumerate() {
        out[0x1000 + 4 * k..0x1004 + 4 * k].copy_from_slice(&w.to_be_bytes());
    }
    out
}

#[test]
fn an_ipl_boots_from_dmem_and_its_pi_dma_places_the_main_code() {
    let ipl = ipl();
    let rep =
        order::check(|| analyze_dd(None, None, Some(&ipl), Options::default())).expect("analyzes");
    assert_eq!(rep.boot, Boot::Ipl);
    assert_eq!(rep.entry, 0xA400_0040);
    let boot = rep
        .segments
        .iter()
        .find(|s| s.origin == SegmentOrigin::BootCode)
        .expect("boot segment");
    assert_eq!(
        (boot.source, boot.offset, boot.len, boot.link),
        (Source::Ipl, 0, 0x1000, Some(0xA400_0000))
    );
    let dma = rep
        .segments
        .iter()
        .find(|s| matches!(s.origin, SegmentOrigin::PiDma { .. }))
        .expect("the PI DMA from 0x06001000 is a segment");
    assert_eq!(
        (dma.source, dma.offset, dma.len, dma.link),
        (Source::Ipl, 0x1000, MAIN_LEN, Some(MAIN))
    );
    let func = |a: u32| rep.functions.iter().find(|f| f.addr == a).map(|f| f.origin);
    assert!(matches!(
        func(0xA400_0040),
        Some(Origin::Entry | Origin::Boot)
    ));
    assert!(
        func(MAIN).is_some(),
        "the main code's first function is found"
    );
    assert!(
        rep.units
            .iter()
            .any(|u| u.source == Source::Ipl && u.offset >= 0x1000 && u.link == Some(MAIN)),
        "{:?}",
        rep.units
    );
    assert!(rep.units.iter().all(|u| u.source == Source::Ipl));
}

#[test]
fn a_cartridge_boots_as_before_and_the_ipl_is_only_mapped() {
    let rom = synth::rom(&synth::Spec::default());
    let ipl = ipl();
    let opts = Options {
        cic: Some(Cic::C6102),
    };
    let with = order::check(|| analyze_dd(Some(&rom), None, Some(&ipl), opts)).expect("analyzes");
    let without = order::check(|| analyze_dd(Some(&rom), None, None, opts)).expect("analyzes");
    assert!(matches!(with.boot, Boot::Standard(_)));
    assert_eq!(with.segments, without.segments);
    assert!(with.units.iter().all(|u| u.source != Source::Ipl));
}

#[test]
fn an_ipl_with_a_disk_adds_the_disk_as_a_source() {
    let ipl = ipl();
    let disk = Disk::parse(&synth::disk(0, 0x8010_0000, &[0u8; 0x100])).expect("parses");
    let rep = order::check(|| analyze_dd(None, Some(&disk), Some(&ipl), Options::default()))
        .expect("analyzes");
    assert_eq!(rep.boot, Boot::Ipl);
    assert!(rep.segments.iter().any(|s| s.source == Source::Ipl));
}
