use super::*;
use relift_gpu_amdgpu::lower::fast_aot::access;

const LOW: u32 = 0x0586_3480;
const HIGH: u32 = 0x0606_1512;

fn sdwa(op: u32, dst: u32, second: u32) -> u32 {
    op << 25 | dst << 17 | second << 9 | 249
}

/// First saturate v18.high (2) into its low word. Subtract v17.low
/// from that low word into high. Repack Z via half FMA (low * high + low)
/// then shift it by 16. Neither consumes the unknown high bytes of its
/// compact conversion. Expect Z=1/4 and W=1.
#[test]
fn both_words_reach_position() {
    for nan in [false, true] {
        let mut words = body(false);
        let code = [
            0x7e24_02ff,
            0x4000_3800,
            0x7e22_02ff,
            if nan { 0x7c01 } else { 0x3a00 },
            sdwa(57, 18, 18),
            LOW,
            sdwa(51, 18, 17),
            HIGH,
            sdwa(57, 18, 18),
            LOW | 0x100,
            0x7e0c_16f9,
            0x0005_0612,
            0x7e18_1712,
            0x7e20_1506,
            0x7e22_02ff,
            0x3c00_0000,
            0x7e26_0280,
            0xd74b_5013,
            272 | 273 << 9 | 273 << 18,
            0x7e0c_16f9,
            0x0005_0613,
            0x7e20_1506,
            0x7e22_0280,
            0xd76f_0010,
            272 | 144 << 9 | 273 << 18,
            0x7e0c_16f9,
            0x0005_0610,
        ];
        let at = words.iter().position(|&w| w == 0x887c0802).unwrap();
        for branch in &mut words[3..5] {
            *branch += code.len() as u32;
        }
        words.splice(at..at, code);
        let ordinary = Graph::decode(Isa::Ps5, &words).unwrap();
        let c = Contract::check_unit(&words, &ordinary, tables(0, 1).unwrap()).unwrap();
        assert!(c.open().runtime_nan_stop_required);
        assert!(!c.open().math_table_required);
        for waves in [1, 2] {
            let module = emit(&c, waves, &USERS, false).unwrap();
            let name = if nan { "unithalf_stop" } else { "unithalf" };
            Case {
                extra: if nan { Extra::Nan } else { Extra::Plain },
                ..Case::default()
            }
            .check(&format!("{name}{waves}"), &module);
            fixture(&format!("{name}{waves}"), "reader", &module.reader);
        }
    }
}

#[test]
fn preserve_is_a_real_operand() {
    for (op, bits) in [
        (sdwa(57, 4, 17), LOW),
        (sdwa(57, 4, 17), LOW | 0x100),
        (sdwa(51, 4, 17), HIGH),
    ] {
        let words = [ONE, 0x7e22_0280, 0x7e24_0280, op, bits, END];
        let observations = analyze(&graph(&words), 9).unwrap();
        assert!(
            observations
                .iter()
                .any(|a| a.word == 3 && a.register == Vector(4) && a.verdict == Verdict::Entry(1))
        );
        let pending = [
            ONE,
            0x7e22_0280,
            0x7e24_0280,
            TYPED,
            DATA,
            op,
            bits,
            VM0,
            END,
        ];
        assert_eq!(prove(&graph(&pending)), Err("vmRead"));
        let waited = [
            ONE,
            0x7e22_0280,
            0x7e24_0280,
            TYPED,
            DATA,
            VM0,
            op,
            bits,
            END,
        ];
        prove(&graph(&waited)).unwrap();
    }
}

#[test]
fn subtract_reads_only_low_but_max_needs_high() {
    let cvt = 0x7e24_1506;
    let init = [0x7e0c_0280, 0x7e22_0280, 0x7e20_0280, cvt];
    for (op, bits) in [(sdwa(51, 16, 17), HIGH), (sdwa(51, 16, 18), 0x0606_1511)] {
        let words = [init.as_slice(), &[op, bits, END]].concat();
        access(&graph(&words), 9).unwrap();
    }
    let words = [init.as_slice(), &[sdwa(57, 16, 18), LOW, END]].concat();
    let err = access(&graph(&words), 9).unwrap_err();
    assert!(err.ends_with("live high half at V_MAX_F16"), "{err}");
    let high = [sdwa(51, 18, 17), 0x0606_1510, 0x7e0c_16f9, 0x0005_0612, END];
    let words = [init.as_slice(), &high].concat();
    access(&graph(&words), 9).unwrap();
}

#[test]
fn only_the_shifted_input_loses_its_high_word() {
    let left = 0xd76f_0010;
    let args = |x: u32, shift: u32, or: u32| x | shift << 9 | or << 18;
    let cvt = 0x7e24_1506;
    let init = [ONE, 0x7e0c_0280, 0x7e22_0280, cvt];
    for (inputs, dead) in [
        (args(274, 144, 273), true),
        (args(274, 143, 273), false),
        (args(274, 145, 273), false),
        (args(274, 273, 273), false),
        (args(273, 144, 274), false),
        (args(274, 144, 274), false),
        (args(273, 274, 273), false),
    ] {
        let words = [init.as_slice(), &[left, inputs, END]].concat();
        let result = access(&graph(&words), 9);
        if dead {
            result.expect("shifted word is dead");
        } else {
            let err = result.unwrap_err();
            assert!(err.ends_with("live high half at V_LSHL_OR_B32"), "{err}");
        }
    }
    let later = [left, args(274, 144, 273), 0x7e20_0312, 0x4a20_2310, END];
    let words = [init.as_slice(), &later].concat();
    let err = access(&graph(&words), 9).unwrap_err();
    assert!(err.ends_with("live high half at V_ADD_NC_U32"), "{err}");
}

#[test]
fn fma_half_selects_each_alias_before_the_write() {
    let args = |a: u32, b: u32, c: u32| a | b << 9 | c << 18;
    let init = [ONE, 0x7e0c_0280, 0x7e20_0280, 0x7e22_0280, 0x7e24_1506];
    for (sources, dead) in [
        (args(274, 273, 273), true),
        (args(273, 273, 274), true),
        (args(274, 273, 274), true),
        (args(273, 274, 273), false),
        (args(274, 274, 273), false),
        (args(273, 274, 274), false),
    ] {
        let words = [init.as_slice(), &[0xd74b_5010, sources, END]].concat();
        let result = access(&graph(&words), 9);
        if dead {
            result.expect("FMA reads low");
        } else {
            let err = result.unwrap_err();
            assert!(err.ends_with("live high half at V_FMA_F16"), "{err}");
        }
    }
    let src = args(274, 273, 273);
    let words = [init.as_slice(), &[0xd74b_5810, src, END]].concat();
    let err = access(&graph(&words), 9).unwrap_err();
    assert!(err.ends_with("live high half at V_FMA_F16"), "{err}");
}
