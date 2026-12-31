use super::*;

/// Each raw four-word load crosses the stride after two words. The
/// formatted read uses both VGPRs; the last read uses s16 and an immediate.
fn program() -> Vec<u32> {
    let mut words = super::program(false);
    let start = words.iter().position(|&w| w == TYPED).unwrap();
    let end = words.iter().position(|&w| w == 0x887c0802).unwrap();
    let loads = [
        0x7e04_0280,
        0xe038_3000,
        0x8003_0a01,
        VM0,
        0x7e04_0284,
        0xe000_3000,
        0x8003_0b01,
        0xbe90_0390,
        0xe030_0004,
        0x1003_0c00,
        VM0,
    ];
    for branch in &mut words[10..12] {
        *branch = *branch - (end - start) as u32 + loads.len() as u32;
    }
    words.splice(start..end, loads);
    words
}

#[test]
fn combined_and_scalar() {
    let words = program();
    let c = contract(&words);
    for waves in [1, 2] {
        let module = emit(&c, waves, &USERS, false).expect("plain MUBUF modes");
        fixture("modes_reader", "spv", &module.reader);
        for denied in [false, true] {
            let prefix = if denied { "modes_denied" } else { "modes" };
            Case {
                modes: true,
                denied,
                ..Case::default()
            }
            .check(&format!("{prefix}{waves}"), &module);
        }
    }
}

#[test]
fn detached_draw() {
    let words = program();
    let c = contract(&words);
    for waves in [1, 2] {
        let module = emit(&c, waves, &USERS, false).unwrap();
        Case {
            modes: true,
            copied: true,
            ..Case::default()
        }
        .check(&format!("copied{waves}"), &module);
    }
}

pub(super) fn copied<'a>(
    name: &str,
    pin: &'a Conditional<'_>,
    mut abi: Vec<u32>,
    mut data: Vec<u32>,
) -> (&'a [u32], Vec<u32>, Vec<u32>) {
    use relift_gpu_amdgpu::lower::fast_body::snapshot::Authored;

    let mut original = program();
    let mut state = controls();
    let copy = Authored::copy(&original, state, &abi, &data).unwrap();
    let check = |snapshot: Authored| snapshot.select(pin).err();
    let mut sibling = original.clone();
    sibling.push(END);
    assert_eq!(
        check(Authored::copy(&sibling, state, &abi, &data).unwrap()),
        Some("FAST snapshot original")
    );
    let short = &data[..data.len() / 2];
    assert_eq!(
        check(Authored::copy(&original, state, &abi, short).unwrap()),
        Some("FAST snapshot window")
    );
    state = with_users(8);
    assert_eq!(
        check(Authored::copy(&original, state, &abi, &data).unwrap()),
        Some("FAST snapshot controls")
    );
    assert_eq!(
        Authored::copy(&original, controls(), &abi[..47], &data).err(),
        Some("FAST snapshot extent")
    );
    abi[80] ^= 1;
    assert_eq!(
        check(Authored::copy(&original, controls(), &abi, &data).unwrap()),
        Some("FAST snapshot lanes")
    );
    abi[80] ^= 1;
    abi[44] ^= 3;
    assert_eq!(
        check(Authored::copy(&original, controls(), &abi, &data).unwrap()),
        Some("FAST snapshot entry")
    );
    abi[44] ^= 3;
    abi[48] = 0;
    assert_eq!(
        check(Authored::copy(&original, controls(), &abi, &data).unwrap()),
        Some("FAST snapshot start")
    );
    original.fill(0);
    abi.fill(0);
    data.fill(0);
    assert_eq!(
        check(Authored::copy(&original, state, &abi, &data).unwrap()),
        Some("FAST snapshot original")
    );
    let draw = copy.select(pin).expect("detached shader after overwrite");
    fixture(name, "vert", draw.reader);
    (draw.compute, draw.entry, draw.window)
}
