use std::collections::BTreeSet;

use relift_wince::program::ProgramError;
use relift_wince::reloc::{RelocFault, apply};
use relift_wince::{Lifted, Program, discover, lift};
use relift_wince_formats::pe::{Error, Image};

use crate::common::*;

const HIGHER: u32 = BASE + 0x0010_0000;
const LOWER: u32 = 0x8000;
const CARRY: u32 = BASE + 0xF000;
const TARGET: u32 = BASE + RDATA;
const PARAM: u16 = 0x9234;
const LOW_SITE: u32 = TEXT + 20;
const HIGH_SITE: u32 = TEXT + 22;
const ADJ_SITE: u32 = TEXT + 24;
const IMAGE_END: u32 = 0x5000;

fn arm_move(top: bool, v: u32) -> u32 {
    (if top { 0xe340_0000 } else { 0xe300_0000 }) | (v >> 12 & 0xF) << 16 | (v & 0xFFF)
}

fn thumb_move(top: bool, v: u32) -> u32 {
    let hi = (if top { 0xf2c0 } else { 0xf240 }) | (v >> 11 & 1) << 10 | (v >> 12 & 0xF);
    let lo = (v >> 8 & 7) << 12 | (v & 0xFF);
    hi | lo << 16
}

fn text(target: u32) -> Vec<u32> {
    vec![
        arm_move(false, target & 0xFFFF),
        arm_move(true, target >> 16),
        thumb_move(false, target & 0xFFFF),
        thumb_move(true, target >> 16),
        target,
        0x0001_1234,
        0x0000_0001,
        0xe12f_ff1e,
    ]
}

fn kinds() -> [(u32, u8, Option<u16>); 7] {
    [
        (TEXT, 5, None),
        (TEXT + 8, 7, None),
        (TEXT + 16, 3, None),
        (LOW_SITE, 2, None),
        (HIGH_SITE, 1, None),
        (ADJ_SITE, 4, Some(PARAM)),
        (TEXT + 28, 0, None),
    ]
}

fn moves() -> Vec<u8> {
    pe(&Spec::flat(&text(TARGET), &kinds()))
}

fn at(bytes: &[u8], base: u32) -> Result<Program, ProgramError> {
    let image = Image::parse(bytes).expect("an image");
    Program::from_image_at(&image, base)
}

fn word(p: &Program, rva: u32) -> u32 {
    p.word(p.base + rva).expect("in the image")
}

fn half(p: &Program, rva: u32) -> u16 {
    (word(p, rva & !3) >> (8 * (rva & 2))) as u16
}

#[test]
fn every_relocation_kind_moves_its_site_at_four_bases() {
    let bytes = moves();
    for base in [BASE, HIGHER, CARRY, LOWER] {
        let p = at(&bytes, base).expect("loads");
        let delta = base.wrapping_sub(BASE);
        let moved = TARGET.wrapping_add(delta);
        assert_eq!((p.base, p.preferred_base), (base, BASE));
        assert_eq!(word(&p, TEXT), arm_move(false, moved & 0xFFFF), "{base:#x}");
        assert_eq!(word(&p, TEXT + 4), arm_move(true, moved >> 16), "{base:#x}");
        assert_eq!(
            word(&p, TEXT + 8),
            thumb_move(false, moved & 0xFFFF),
            "{base:#x}"
        );
        assert_eq!(
            word(&p, TEXT + 12),
            thumb_move(true, moved >> 16),
            "{base:#x}"
        );
        assert_eq!(word(&p, TEXT + 16), moved, "{base:#x}");
        assert_eq!(
            half(&p, LOW_SITE),
            0x1234u16.wrapping_add(delta as u16),
            "{base:#x}"
        );
        assert_eq!(
            half(&p, HIGH_SITE),
            1u16.wrapping_add((delta >> 16) as u16),
            "{base:#x}"
        );
        let adj = (1u32 << 16)
            .wrapping_add(i32::from(PARAM as i16) as u32)
            .wrapping_add(delta)
            .wrapping_add(0x8000)
            >> 16;
        assert_eq!(u32::from(half(&p, ADJ_SITE)), adj, "{base:#x}");
        assert_eq!(word(&p, TEXT + 28), 0xe12f_ff1e, "{base:#x}");
    }
}

#[test]
fn from_image_is_from_image_at_the_preferred_base() {
    let bytes = moves();
    let image = Image::parse(&bytes).expect("an image");
    let a = Program::from_image(&image).expect("loads");
    let b = at(&bytes, BASE).expect("loads");
    assert_eq!(a.image, b.image);
    assert_eq!(a.roots(), b.roots());
}

fn shifted(p: &Program, rva: u32) -> u32 {
    p.base + rva
}

#[test]
fn every_address_the_program_keeps_moves_with_the_base() {
    let bytes = pe(&Spec::rebasable());
    let image = Image::parse(&bytes).expect("an image");
    let p0 = Program::from_image(&image).expect("loads");
    for base in [HIGHER, LOWER, CARRY] {
        let p = Program::from_image_at(&image, base).expect("loads");
        let delta = base.wrapping_sub(BASE);
        assert_eq!(
            p.entry.map(|l| l.addr),
            p0.entry.map(|l| l.addr.wrapping_add(delta))
        );
        let shift = |v: &[relift_cpu_arm32_analyze::Loc]| -> Vec<(u32, bool)> {
            v.iter()
                .map(|l| (l.addr.wrapping_sub(p.base), l.thumb))
                .collect()
        };
        let shift0 = |v: &[relift_cpu_arm32_analyze::Loc]| -> Vec<(u32, bool)> {
            v.iter()
                .map(|l| (l.addr.wrapping_sub(p0.base), l.thumb))
                .collect()
        };
        assert_eq!(shift(&p.pdata), shift0(&p0.pdata));
        assert_eq!(shift(&p.tls_callbacks), shift0(&p0.tls_callbacks));
        let exports: Vec<_> = p
            .exports
            .iter()
            .map(|e| (e.loc.addr - p.base, &e.name))
            .collect();
        let exports0: Vec<_> = p0
            .exports
            .iter()
            .map(|e| (e.loc.addr - p0.base, &e.name))
            .collect();
        assert_eq!(exports, exports0);
        assert_eq!(p.roots().len(), p0.roots().len());
        for (a, b) in p.regions.iter().zip(&p0.regions) {
            assert_eq!(a.addr - p.base, b.addr - p0.base);
        }
        for (a, b) in p.imports.iter().zip(&p0.imports) {
            assert_eq!((a.id, a.slot - p.base), (b.id, b.slot - p0.base));
            assert_eq!(
                p.word(a.slot),
                Some(relift_wince::program::IMPORT_BASE + 4 * a.id)
            );
        }
        let mut rel: Vec<_> = p.relocated.iter().map(|a| a - p.base).collect();
        let mut rel0: Vec<_> = p0.relocated.iter().map(|a| a - p0.base).collect();
        rel.sort_unstable();
        rel0.sort_unstable();
        assert_eq!(rel, rel0);
        assert_eq!(
            p.word(shifted(&p, RDATA + 0x200)),
            Some(VMETH0.wrapping_add(delta))
        );
        assert!(p.is_code(shifted(&p, TEXT)));
    }
}

fn locations(p: &Program) -> BTreeSet<(u32, bool)> {
    discover(p)
        .report
        .functions
        .keys()
        .map(|l| (l.addr.wrapping_sub(p.base), l.thumb))
        .collect()
}

#[test]
fn discovery_finds_the_same_functions_shifted_at_every_base() {
    let bytes = pe(&Spec::rebasable());
    let image = Image::parse(&bytes).expect("an image");
    let p0 = Program::from_image(&image).expect("loads");
    let want = locations(&p0);
    assert!(want.len() >= 15, "{}", want.len());
    let d0 = discover(&p0);
    assert!(d0.unlifted.is_empty(), "{:?}", d0.unlifted);
    for base in [HIGHER, LOWER, CARRY] {
        let p = Program::from_image_at(&image, base).expect("loads");
        let d = discover(&p);
        assert_eq!(locations(&p), want, "{base:#x}");
        assert!(d.unlifted.is_empty(), "{base:#x}: {:?}", d.unlifted);
        assert!(d.unresolved.is_empty(), "{base:#x}: {:?}", d.unresolved);
        assert_eq!(d.instructions, d0.instructions);
        assert_eq!((d.candidates, d.dropped), (d0.candidates, d0.dropped));
        let sites: Vec<_> = d
            .import_sites
            .iter()
            .map(|(a, i)| (a - p.base, *i))
            .collect();
        let sites0: Vec<_> = d0
            .import_sites
            .iter()
            .map(|(a, i)| (a - p0.base, *i))
            .collect();
        assert_eq!(sites, sites0);
    }
}

fn normalized(l: &Lifted, base: u32, size: u32) -> Vec<(String, String)> {
    l.output
        .files
        .iter()
        .map(|f| (strip(&f.name, base, size), strip(&f.text, base, size)))
        .collect()
}

fn strip(text: &str, base: u32, size: u32) -> String {
    let b = text.as_bytes();
    let mut out = String::new();
    let mut i = 0;
    while i < b.len() {
        let hex_start = if b[i..].starts_with(b"0x") {
            Some(i + 2)
        } else if b[i] == b'_' && i + 1 < b.len() && b[i + 1].is_ascii_hexdigit() {
            Some(i + 1)
        } else {
            None
        };
        let Some(s) = hex_start else {
            out.push(b[i] as char);
            i += 1;
            continue;
        };
        let end = s + b[s..].iter().take_while(|c| c.is_ascii_hexdigit()).count();
        let value = u32::from_str_radix(&text[s..end], 16).ok();
        match value {
            Some(v) if end - s >= 4 && v.wrapping_sub(base) < size => {
                out.push_str(&text[i..s]);
                out.push_str(&format!("@{:x}", v - base));
            }
            _ => out.push_str(&text[i..end]),
        }
        i = end;
    }
    out
}

#[test]
fn the_lifted_c_at_two_bases_differs_only_in_addresses() {
    let bytes = pe(&Spec::rebasable());
    let image = Image::parse(&bytes).expect("an image");
    let p0 = Program::from_image(&image).expect("loads");
    let size = p0.image.len() as u32;
    let l0 = lift(&p0);
    let want = normalized(&l0, p0.base, size);
    assert!(!want.is_empty());
    for base in [HIGHER] {
        let p = Program::from_image_at(&image, base).expect("loads");
        let l = lift(&p);
        assert_eq!(l.output.undefined, 0);
        let got = normalized(&l, base, size);
        assert_eq!(got.len(), want.len());
        for (g, w) in got.iter().zip(&want) {
            assert_eq!(g.0, w.0, "{base:#x}");
            if g.1 != w.1 {
                let n =
                    g.1.bytes()
                        .zip(w.1.bytes())
                        .take_while(|(a, b)| a == b)
                        .count();
                panic!(
                    "{base:#x}: {}: {:?} against {:?}",
                    g.0,
                    &g.1[n.saturating_sub(80)..(n + 80).min(g.1.len())],
                    &w.1[n.saturating_sub(80)..(n + 80).min(w.1.len())]
                );
            }
        }
        let raw: String = l.output.files.iter().map(|f| f.text.as_str()).collect();
        assert_ne!(
            raw,
            l0.output
                .files
                .iter()
                .map(|f| f.text.as_str())
                .collect::<String>()
        );
    }
}

#[test]
fn an_image_without_relocations_loads_only_at_its_preferred_base() {
    let mut s = Spec::flat(&text(TARGET), &[]);
    s.stripped = true;
    let bytes = pe(&s);
    assert!(at(&bytes, BASE).is_ok());
    let e = at(&bytes, HIGHER).expect_err("refused");
    assert_eq!(
        e,
        ProgramError::Stripped {
            preferred: BASE,
            base: HIGHER
        }
    );
    assert!(e.to_string().contains("stripped"));
}

#[test]
fn an_image_that_does_not_reach_the_import_window_is_refused() {
    let bytes = moves();
    assert!(matches!(
        at(&bytes, 0xFFEF_C000),
        Err(ProgramError::Base(0xFFEF_C000))
    ));
}

#[test]
fn a_type_no_machine_defines_is_a_named_error() {
    let bytes = pe(&Spec::flat(&text(TARGET), &[(TEXT, 8, None)]));
    let e = at(&bytes, HIGHER).expect_err("refused");
    assert_eq!(
        e,
        ProgramError::Relocation {
            rva: TEXT,
            fault: RelocFault::Unknown(8)
        }
    );
    assert_eq!(
        e.to_string(),
        "relocation at rva 0x1000: unknown relocation type 8"
    );
}

#[test]
fn a_fixup_that_runs_past_the_image_is_a_named_error() {
    for (kind, site) in [
        (3u8, IMAGE_END - 2),
        (5, IMAGE_END - 4),
        (7, IMAGE_END - 6),
        (2, IMAGE_END - 1),
    ] {
        let bytes = pe(&Spec::flat(&text(TARGET), &[(site, kind, None)]));
        let e = at(&bytes, HIGHER).expect_err("refused");
        let fault = match e {
            ProgramError::Relocation { rva, fault } => {
                assert_eq!(rva, site);
                fault
            }
            other => panic!("{other:?}"),
        };
        assert_eq!(fault, RelocFault::Outside, "kind {kind}");
    }
}

#[test]
fn an_entry_outside_the_image_is_refused_when_the_image_is_read() {
    let bytes = pe(&Spec::flat(&text(TARGET), &[(IMAGE_END + 8, 3, None)]));
    assert!(matches!(
        Image::parse(&bytes),
        Err(Error::Directory {
            name: "relocations",
            ..
        })
    ));
}

#[test]
fn a_mov32_fixup_on_other_instructions_is_a_named_error() {
    for (kind, thumb) in [(5u8, false), (7, true)] {
        let bytes = pe(&Spec::flat(&text(TARGET), &[(TEXT + 16, kind, None)]));
        let e = at(&bytes, HIGHER).expect_err("refused");
        assert_eq!(
            e,
            ProgramError::Relocation {
                rva: TEXT + 16,
                fault: RelocFault::NotMov32 { thumb }
            }
        );
        assert!(e.to_string().contains("MOVW and MOVT"));
    }
}

#[test]
fn a_mips_jump_relocation_is_the_mips_image_error() {
    let mut s = Spec::flat(&text(TARGET), &[(TEXT, 5, None)]);
    s.machine = 0x166;
    let bytes = pe(&s);
    let image = Image::parse(&bytes).expect("an image");
    let mut mapped = image.load().expect("maps");
    let (rva, fault) = apply(&image, &mut mapped, 0x1000).expect_err("refused");
    assert_eq!((rva, fault), (TEXT, RelocFault::Mips));
    assert_eq!(fault.to_string(), "MIPS image");
    assert!(matches!(
        Program::from_image_at(&image, HIGHER),
        Err(ProgramError::Cpu { .. })
    ));
}

#[test]
fn a_seeded_fuzz_over_the_relocation_table_never_panics() {
    let mut x = 0x2545_F491_4F6C_DD1Du64;
    let mut next = move || {
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        x
    };
    let mut loaded = 0;
    let mut refused = 0;
    for _ in 0..400 {
        let n = (next() % 24) as usize;
        let entries: Vec<(u32, u8, Option<u16>)> = (0..n)
            .map(|_| {
                let rva = (next() % 0x5400) as u32;
                let kind = (next() % 16) as u8;
                let param = (kind == 4).then_some(next() as u16);
                (rva, kind, param)
            })
            .collect();
        let mut s = Spec::flat(&text(TARGET), &entries);
        s.machine = if next() % 8 == 0 { 0x166 } else { 0x1C0 };
        let bytes = pe(&s);
        let Ok(image) = Image::parse(&bytes) else {
            refused += 1;
            continue;
        };
        let base = (next() as u32) & 0xFFFF_0000;
        match Program::from_image_at(&image, base) {
            Ok(p) => {
                loaded += 1;
                assert_eq!(p.base, base);
            }
            Err(_) => refused += 1,
        }
        let mut mapped = image.load().expect("maps");
        let _ = apply(&image, &mut mapped, next() as u32);
    }
    assert!(loaded > 0 && refused > 0, "{loaded} {refused}");
}

#[test]
fn the_lifted_functions_below_the_preferred_base_are_the_same_set() {
    let bytes = pe(&Spec::rebasable());
    let image = Image::parse(&bytes).expect("an image");
    let p0 = Program::from_image(&image).expect("loads");
    let p = Program::from_image_at(&image, LOWER).expect("loads");
    let (l0, l) = (lift(&p0), lift(&p));
    assert_eq!(l.output.undefined, 0);
    assert_eq!(l.found.functions(), l0.found.functions());
    assert_eq!(l.found.instructions, l0.found.instructions);
    assert_eq!(l.output.files.len(), l0.output.files.len());
}
