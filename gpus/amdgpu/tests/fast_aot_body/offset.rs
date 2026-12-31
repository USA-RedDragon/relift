use super::*;

const LOAD: [u32; 3] = [0xf400_0502, 0xfa00_0020, LG0];

/// Replace the leader's W load with four words starting one word earlier.
/// s21 supplies W, and s20 may itself have held the pre-write offset.
fn load(setup: &[u32], source: u32, displacement: i32) -> Vec<u32> {
    let mut words = body(false);
    let at = words.iter().position(|&w| w == 0xf400_0502).unwrap();
    for branch in &mut words[3..5] {
        *branch += setup.len() as u32;
    }
    let offset = source << 25 | (displacement as u32 & 0x1f_ffff);
    words[at..at + 4].copy_from_slice(&[0xf408_0502, offset, LG0, 0x7e18_0215]);
    words.splice(at..at, setup.iter().copied());
    words
}

#[test]
fn checked_offsets() {
    let top = [0xbe84_03ff, 0xffff_ffe8, 0xbe85_03ff, 0x0000_ffff];
    for (name, setup, source, displacement, fault, reads) in [
        ("input", &[][..], 2, 12, 0, 12),
        ("loaded", &LOAD, 20, 4, 0, 13),
        ("computed", &[0x8014_8c02], 20, 0, 0, 12),
        ("low", &[0xbeea_0394], 106, -4, 0, 12),
        ("high", &[0xbeeb_0390], 107, 0, 0, 12),
        ("denied", &LOAD, 20, 12, 1 << 19, 9),
        ("align", &LOAD, 20, 2, 1 << 17, 9),
        ("negative", &LOAD, 20, -16, 1 << 18, 9),
        ("wrap", &top, 2, 12, 1 << 18, 8),
    ] {
        let words = load(setup, source, displacement);
        let c = Contract::check(graph(&words), tables(0, 1).unwrap()).unwrap();
        for waves in [1, 2] {
            let module = emit(&c, waves, &USERS, false).expect("checked raw offset");
            let key = format!("offset_{name}{waves}");
            fixture(&key, "reader", &module.reader);
            Case {
                offset: Some((fault, reads)),
                ..Case::default()
            }
            .check(&key, &module);
        }
    }
}

#[test]
fn range_boundary() {
    use relift_gpu_amdgpu::lower::fast_body::emit_keyed;

    for (name, displacement, fault, reads) in [("last", 12, 0, 12), ("split", 16, 1 << 19, 8)] {
        let words = load(&[], 2, displacement);
        let c = Contract::check(graph(&words), tables(0, 1).unwrap()).unwrap();
        for waves in [1, 2] {
            let module = emit_keyed(&c, waves, &USERS, false, None, Some(2)).unwrap();
            let key = format!("offset_{name}{waves}");
            fixture(&key, "reader", &module.reader);
            Case {
                offset: Some((fault, reads)),
                ..Case::default()
            }
            .check(&key, &module);
        }
    }
}

#[test]
fn pending_and_missing_offsets() {
    let words = load(&LOAD[..2], 20, 4);
    assert_eq!(prove(&graph(&words)), Err("scalarRead"));
    let words = load(&[], 20, 4);
    let c = Contract::check(graph(&words), tables(0, 1).unwrap()).unwrap();
    assert_eq!(
        emit(&c, 1, &USERS, false).unwrap_err(),
        "FAST user capacity"
    );
}
