//! Discovery on synthetic 3DSX and CXI programs built at test time.

use relift_3ds_analyze::{Kind, Loc, Platform, Program, UnitId, region};
use relift_3ds_formats::synth;

const BASE: u32 = 0x0010_0000;

/// The program every test runs:
///
/// - `0x00` entry: loads a Thumb pointer from the literal at `0x1C`
///   (relocated), calls it with `BLX r0`, calls `func_b`, then
///   `svc ExitProcess`;
/// - `0x10` `func_rel`: `BX LR`, reached only by the data word that a
///   relocation points at it;
/// - `0x14` a Thumb leaf (`BX LR`);
/// - `0x24` `func_b`: reads TLS, LDREX/STREX, then tail-calls `0x38`;
/// - `0x38` `tail`: `svc 0x32`, `BX LR`.
fn code() -> Vec<u32> {
    vec![
        0xE59F_0014,
        0xE12F_FF30,
        0xEB00_0005,
        0xEF00_0003,
        0xE12F_FF1E,
        0x46C0_4770,
        0x0000_0000,
        0x0000_0015,
        0x0000_0000,
        0xEE1D_0F70,
        0xE190_1F9F,
        0xE180_2F91,
        0xEA00_0000,
        0x0000_0000,
        0xEF00_0032,
        0xE12F_FF1E,
    ]
}

fn x3dsx() -> Vec<u8> {
    synth::x3dsx(&synth::X3dsxSpec {
        code: code(),
        data: vec![0x10],
        bss: 0x40,
        abs: [vec![(7, 1)], Vec::new(), vec![(0, 1)]],
        ..Default::default()
    })
}

fn entries(p: &Program) -> Vec<Loc> {
    let r = p.analyze();
    assert_eq!(r.len(), 1);
    r[0].report.functions.keys().copied().collect()
}

#[test]
fn the_3dsx_is_laid_out_at_its_base_with_relocation_seeds() {
    let p = Program::from_3dsx(&x3dsx()).expect("reads");
    let u = &p.units[0];
    assert_eq!(u.id, UnitId::Exe);
    assert_eq!(u.text.base, BASE);
    assert_eq!(u.data.base, BASE + 0x1000);
    assert_eq!(u.range(), (BASE, BASE + 0x1000 + 4 + 0x40));
    assert_eq!(u.roots, [Loc::rom(BASE, false)]);
    let seeds: Vec<Loc> = u.relocated.iter().copied().collect();
    assert_eq!(
        seeds,
        [Loc::rom(BASE + 0x10, false), Loc::rom(BASE + 0x14, true)]
    );
}

#[test]
fn discovery_finds_every_function_and_its_state() {
    let p = Program::from_3dsx(&x3dsx()).expect("reads");
    let found = entries(&p);
    for want in [
        Loc::rom(BASE, false),
        Loc::rom(BASE + 0x10, false),
        Loc::rom(BASE + 0x14, true),
        Loc::rom(BASE + 0x24, false),
        Loc::rom(BASE + 0x38, false),
    ] {
        assert!(found.contains(&want), "{want} in {found:?}");
    }
    assert!(!found.contains(&Loc::rom(BASE + 0x14, false)));
}

#[test]
fn svc_numbers_come_from_the_low_byte_and_exit_process_does_not_return() {
    let p = Program::from_3dsx(&x3dsx()).expect("reads");
    let r = &p.analyze()[0].report;
    let mut svcs: Vec<u8> = r.swis.iter().map(|s| s.number).collect();
    svcs.sort_unstable();
    svcs.dedup();
    assert_eq!(svcs, [0x03, 0x32]);
    let entry = &r.functions[&Loc::rom(BASE, false)];
    assert!(
        entry
            .instructions
            .contains_key(&Loc::rom(BASE + 0x0C, false))
    );
    assert!(
        !entry
            .instructions
            .contains_key(&Loc::rom(BASE + 0x10, false))
    );
}

#[test]
fn literal_pools_are_data_and_never_code() {
    let p = Program::from_3dsx(&x3dsx()).expect("reads");
    let r = &p.analyze()[0].report;
    let insts = r.instructions();
    assert!(!insts.contains_key(&Loc::rom(BASE + 0x1C, false)));
    assert!(r.data.iter().any(|&(a, _)| a == BASE + 0x1C));
}

#[test]
fn a_vfp_word_is_crossed_with_its_core_effect() {
    let mut c = code();
    c[3] = 0xEE10_3A10;
    c.push(0xEF00_0003);
    let x = synth::x3dsx(&synth::X3dsxSpec {
        code: c,
        data: vec![0x10],
        abs: [vec![(7, 1)], Vec::new(), vec![(0, 1)]],
        ..Default::default()
    });
    let r = &Program::from_3dsx(&x).expect("reads").analyze()[0].report;
    assert!(
        !r.unresolved
            .iter()
            .any(|u| u.at == Loc::rom(BASE + 0x0C, false)),
        "{:?}",
        r.unresolved
    );
    let entry = &r.functions[&Loc::rom(BASE, false)];
    assert!(
        entry
            .instructions
            .contains_key(&Loc::rom(BASE + 0x0C, false))
    );
}

#[test]
fn a_cxi_runs_at_its_code_set_addresses() {
    let mut code_bytes = synth::words(&code());
    code_bytes.resize(0x1000, 0);
    code_bytes.extend(vec![0u8; 0x1000]);
    code_bytes.extend(synth::words(&[BASE + 0x10]));
    let exheader = synth::ExHeaderSpec {
        text: (BASE, code().len() as u32 * 4),
        rodata: (BASE + 0x1000, 0x10),
        data: (BASE + 0x2000, 4),
        ..Default::default()
    };
    let n = synth::ncch(&synth::NcchSpec {
        exheader: Some(exheader),
        code: code_bytes,
        ..Default::default()
    });
    let ncch = relift_3ds_formats::Ncch::parse(&n).expect("parses");
    let h = ncch.exheader().expect("reads").expect("a CXI");
    let p = Program::from_code(&h, &ncch.code().expect("code")).expect("reads");
    let u = &p.units[0];
    assert_eq!(u.text.base, BASE);
    assert_eq!(u.data.base, BASE + 0x2000);
    assert!(u.relocated.is_empty());
    let found = entries(&p);
    assert!(found.contains(&Loc::rom(BASE + 0x24, false)), "{found:?}");
    assert!(found.contains(&Loc::rom(BASE + 0x38, false)), "{found:?}");
}

#[test]
fn the_memory_map_holds_the_horizon_regions() {
    assert_eq!(region(0x0800_0000), Kind::Ram);
    assert_eq!(region(0x0FFF_FFFC), Kind::Ram);
    assert_eq!(region(0x1400_0000), Kind::Ram);
    assert_eq!(region(0x1FF8_0000), Kind::Ram);
    assert_eq!(region(0x1FF8_2000), Kind::Ram);
    assert_eq!(region(0x3000_0000), Kind::Ram);
    assert_eq!(region(0x0000_0000), Kind::Other);
    assert_eq!(region(0x1EC0_0000), Kind::Other);
    let p = Program::from_3dsx(&x3dsx()).expect("reads");
    let ctr = p.platform(0).expect("a platform");
    assert_eq!(ctr.kind(BASE), Kind::Image);
    assert_eq!(ctr.kind(BASE + 0x1000 + 0x20), Kind::Ram);
    assert!(ctr.code_addr(BASE + 0x10));
    assert!(!ctr.code_addr(BASE + 0x1000));
    assert_eq!(ctr.swi_number(0xEF00_0032, false), 0x32);
    assert_eq!(ctr.swi_number(0xDF24, true), 0x24);
}
