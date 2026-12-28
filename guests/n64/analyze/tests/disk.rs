//! Discovery over synthetic 64DD disks: MIPS words assembled here, placed in
//! a disk built by `relift_n64_formats::synth` (and a ROM). No game data.

mod order;
use relift_n64_analyze::{
    Boot, Options, Origin, Report, SegmentOrigin, Source, analyze_disk, analyze_disks,
};
use relift_n64_formats::disk::{USER_LBA, lba_size};
use relift_n64_formats::synth::{self, Spec};
use relift_n64_formats::{Cic, Disk};

const T0: u32 = 8;
const SP: u32 = 29;
const RA: u32 = 31;

fn i(op: u32, rs: u32, rt: u32, imm: u16) -> u32 {
    op << 26 | rs << 21 | rt << 16 | u32::from(imm)
}
fn r(rs: u32, rt: u32, rd: u32, sa: u32, funct: u32) -> u32 {
    rs << 21 | rt << 16 | rd << 11 | sa << 6 | funct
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
    r(rs, 0, 0, 0, 8)
}
const NOP: u32 = 0;

const ENTRY: u32 = 0x8000_0400;
const LOAD: u32 = 0x8010_0000;
const FAR: u32 = 0x8020_0000;
const FAR_LBA: u32 = 30;

/// A run of functions linked at `base` that call each other: each has a
/// frame, filler, a call to the next one and a return. The filler length
/// follows a pseudo-random sequence, so no spacing between starts repeats
/// often enough to outvote the link address.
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

fn bytes(words: &[u32]) -> Vec<u8> {
    words.iter().flat_map(|w| w.to_be_bytes()).collect()
}

/// The offset of LBA `lba` in an NDD dump of disk type 0.
fn lba_pos(lba: u32) -> usize {
    (0..lba).map(|l| lba_size(0, l) as usize).sum()
}

/// A disk whose boot (one LBA, linked at `LOAD`) holds six functions that
/// call each other, and whose LBA `FAR_LBA` holds an overlay linked at
/// `FAR` that the boot code never calls.
fn disk() -> Disk {
    let mut ndd = synth::disk(0, LOAD, &bytes(&overlay(LOAD, 6)));
    let far = bytes(&overlay(FAR, 24));
    let at = lba_pos(FAR_LBA);
    ndd[at..at + far.len()].copy_from_slice(&far);
    Disk::parse(&ndd).expect("the disk parses")
}

fn far_offset() -> u32 {
    (USER_LBA..FAR_LBA).map(|l| lba_size(0, l)).sum()
}

fn function(rep: &Report, addr: u32) -> Option<Origin> {
    rep.functions
        .iter()
        .find(|f| f.addr == addr)
        .map(|f| f.origin)
}

fn opts() -> Options {
    Options {
        cic: Some(Cic::C6102),
    }
}

fn region_at(rep: &Report, off: u32) -> Option<relift_n64_analyze::Segment> {
    rep.segments.iter().copied().find(|s| {
        s.source == Source::Disk(0)
            && matches!(s.origin, SegmentOrigin::Region { .. })
            && s.offset <= off
            && off < s.offset + s.len
    })
}

#[test]
fn a_disk_only_title_boots_at_the_load_address_and_finds_code_a_later_lba_range_holds() {
    let d = disk();
    let rep = order::check(|| analyze_disk(None, Some(&d), opts())).expect("analyzes");
    assert_eq!(
        rep.boot,
        Boot::Disk {
            load_addr: LOAD,
            blocks: 1
        }
    );
    assert_eq!(rep.entry, LOAD);
    let boot = rep.segments[0];
    assert_eq!(boot.source, Source::Disk(0));
    assert_eq!(boot.origin, SegmentOrigin::DiskBoot);
    assert_eq!((boot.offset, boot.link), (0, Some(LOAD)));
    assert_eq!(boot.len, lba_size(0, USER_LBA) & !3);
    assert_eq!(function(&rep, LOAD), Some(Origin::Entry));
    assert!(
        rep.units
            .iter()
            .any(|u| u.source == Source::Disk(0) && u.offset == 0 && u.link == Some(LOAD))
    );
    let far = far_offset();
    let seg = region_at(&rep, far).expect("a region segment at the later LBA range");
    assert_eq!(seg.link, Some(FAR - (far - seg.offset)), "{seg:?}");
    assert_eq!(function(&rep, FAR), Some(Origin::Prologue));
    let u = rep
        .units
        .iter()
        .find(|u| u.source == Source::Disk(0) && u.offset <= far && far < u.offset + u.len)
        .expect("a unit holds the far code");
    assert_eq!(u.link.map(|l| l + (far - u.offset)), Some(FAR));
    assert_eq!(u.reloc, 0);
}

#[test]
fn a_cartridge_boots_as_usual_and_the_disk_is_one_more_source() {
    let d = disk();
    let mut b = synth::rom(&Spec {
        entry: ENTRY,
        len: 0x10_2000,
        ..Spec::default()
    });
    b[0x1000..].fill(0);
    let at = (ENTRY - 0x8000_0400) as usize + 0x1000;
    b[at..at + 8].copy_from_slice(&bytes(&[jr(RA), NOP]));
    let rep = order::check(|| analyze_disk(Some(&b), Some(&d), opts())).expect("analyzes");
    assert_eq!(rep.boot, Boot::Standard(Cic::C6102));
    assert_eq!(rep.entry, ENTRY);
    assert!(
        rep.segments
            .iter()
            .all(|s| s.origin != SegmentOrigin::DiskBoot)
    );
    assert_eq!(function(&rep, ENTRY), Some(Origin::Entry));
    let far = far_offset();
    let seg = region_at(&rep, far).expect("the far region is found in the disk");
    assert_eq!(seg.link, Some(FAR - (far - seg.offset)));
    assert_eq!(function(&rep, FAR), Some(Origin::Prologue));
    let boot = region_at(&rep, 0).expect("the disk's first LBA is a region too");
    assert_eq!(boot.link, Some(LOAD - (0 - boot.offset)));
    assert_eq!(function(&rep, LOAD), Some(Origin::Prologue));
}

#[test]
fn analyzing_nothing_is_an_error() {
    assert!(order::check(|| analyze_disk(None, None, opts())).is_err());
}

const SECOND: u32 = 0x8030_0000;

/// A disk whose LBA `FAR_LBA` holds an overlay linked at `SECOND`, which the
/// first disk's code never reaches.
fn second_disk() -> Disk {
    let mut ndd = synth::disk(0, LOAD, &bytes(&overlay(LOAD, 6)));
    let far = bytes(&overlay(SECOND, 24));
    let at = lba_pos(FAR_LBA);
    ndd[at..at + far.len()].copy_from_slice(&far);
    Disk::parse(&ndd).expect("the disk parses")
}

#[test]
fn every_disk_is_a_source_and_its_code_becomes_units() {
    let (a, b) = (disk(), second_disk());
    let rep = order::check(|| analyze_disks(None, &[&a, &b], None, opts())).expect("analyzes");
    assert_eq!(
        rep.boot,
        Boot::Disk {
            load_addr: LOAD,
            blocks: 1
        }
    );
    let far = far_offset();
    let unit_at = |n: u32, link: u32| {
        rep.units.iter().any(|u| {
            u.source == Source::Disk(n)
                && u.offset <= far
                && far < u.offset + u.len
                && u.link.map(|l| l + (far - u.offset)) == Some(link)
        })
    };
    assert!(unit_at(0, FAR), "the first disk's far code is a unit");
    assert!(unit_at(1, SECOND), "the second disk's far code is a unit");
    assert!(
        rep.units
            .iter()
            .any(|u| u.source == Source::Disk(1) && u.offset == 0),
        "the second disk's boot-sized code is lifted too"
    );
    assert_eq!(function(&rep, FAR), Some(Origin::Prologue));
    assert_eq!(function(&rep, SECOND), Some(Origin::Prologue));
    let one = order::check(|| analyze_disks(None, &[&a], None, opts())).expect("analyzes");
    assert!(one.units.iter().all(|u| u.source != Source::Disk(1)));
}
