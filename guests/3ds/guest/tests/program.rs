//! A synthetic 3DSX lifted to C: SVC traps, the TLS read and the
//! exclusives reach the runtime, and every instruction found is emitted.

use relift_3ds::program::{import_3dsx, import_cxi, lift};
use relift_3ds_formats::synth;

const BASE: u32 = 0x0010_0000;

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

fn c_text(units: &relift_3ds_analyze::Program) -> (String, relift_3ds::program::Lifted) {
    let reports = units.analyze();
    let lifted = lift(units, &reports, [7; 32]);
    let text = lifted
        .units
        .iter()
        .flat_map(|u| u.output.files.iter())
        .filter(|f| f.name.ends_with(".c"))
        .map(|f| f.text.clone())
        .collect();
    (text, lifted)
}

#[test]
fn a_3dsx_lifts_to_c_with_svc_tls_and_exclusives() {
    let x = synth::x3dsx(&synth::X3dsxSpec {
        code: code(),
        data: vec![0x10],
        abs: [vec![(7, 1)], Vec::new(), vec![(0, 1)]],
        ..Default::default()
    });
    let units = import_3dsx(&x).expect("reads");
    let (c, lifted) = c_text(&units);
    assert!(lifted.unlifted.is_empty(), "{:?}", lifted.unlifted);
    assert!(lifted.functions() >= 5, "{}", lifted.functions());
    for want in [
        "rl_3ds_svc(c, mem, 0x3u)",
        "rl_3ds_svc(c, mem, 0x32u)",
        "rl_3ds_tls(c)",
        "rl_3ds_excl_load(c, mem,",
        "rl_3ds_excl_store(c, mem,",
    ] {
        assert!(c.contains(want), "{want} missing");
    }
    assert!(
        !c.contains("rl_undefined("),
        "an instruction was emitted as undefined"
    );
    for name in [
        "ctr_exe_a_00100000",
        "ctr_exe_t_00100014",
        "ctr_exe_a_00100038",
    ] {
        assert!(c.contains(name), "{name} missing");
    }
    assert_eq!(units.units[0].text.base, BASE);
}

#[test]
fn a_vfp_word_lifts_to_the_vfp_registers() {
    let mut c = code();
    c[3] = 0xEE10_3A10;
    c.push(0xEF00_0003);
    let x = synth::x3dsx(&synth::X3dsxSpec {
        code: c,
        data: vec![0x10],
        abs: [vec![(7, 1)], Vec::new(), vec![(0, 1)]],
        ..Default::default()
    });
    let units = import_3dsx(&x).expect("reads");
    let (text, lifted) = c_text(&units);
    assert!(lifted.unlifted.is_empty(), "{:?}", lifted.unlifted);
    assert!(text.contains("c->d[0]"), "VMOV r3, s0 reads d0");
    assert!(!text.contains("rl_undefined("));
}

#[test]
fn a_decrypted_cxi_imports_and_lifts() {
    let mut code_bytes = synth::words(&code());
    code_bytes.resize(0x2000, 0);
    code_bytes.extend(synth::words(&[BASE + 0x10]));
    let n = synth::ncch(&synth::NcchSpec {
        exheader: Some(synth::ExHeaderSpec {
            text: (BASE, code().len() as u32 * 4),
            rodata: (BASE + 0x1000, 0x10),
            data: (BASE + 0x2000, 4),
            ..Default::default()
        }),
        code: code_bytes,
        ..Default::default()
    });
    let units = import_cxi(&n).expect("reads");
    let (c, lifted) = c_text(&units);
    assert!(lifted.unlifted.is_empty(), "{:?}", lifted.unlifted);
    assert!(c.contains("rl_3ds_svc(c, mem, 0x32u)"));
    let enc = synth::NcchSpec {
        flag7: 0,
        ..Default::default()
    };
    assert!(import_cxi(&synth::ncch(&enc)).is_err());
}

#[test]
fn lifted_switch_keeps_local_cases() {
    let x = synth::x3dsx(&synth::X3dsxSpec {
        code: vec![
            0xE350_0002,
            0x908F_F100,
            0xE12F_FF1E,
            0xEA00_0001,
            0xEA00_0001,
            0xEA00_0001,
            0xE12F_FF1E,
            0xE12F_FF1E,
            0xE12F_FF1E,
        ],
        ..Default::default()
    });
    let units = import_3dsx(&x).expect("reads");
    let (c, lifted) = c_text(&units);
    assert!(lifted.unlifted.is_empty());
    for addr in [BASE + 12, BASE + 16, BASE + 20] {
        assert!(c.contains(&format!("case UINT64_C({addr:#x}): goto L_{addr:x};")));
    }
}
