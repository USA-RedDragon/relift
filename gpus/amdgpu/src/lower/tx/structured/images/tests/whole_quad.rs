use super::{PREFIX, SAMPLE, TAIL, check};

const ZERO: [u32; 2] = [0xf09c0f08, SAMPLE[1]];

#[test]
fn exact_lod_preserves_the_entire_module() {
    let exact = [&PREFIX[..5], &PREFIX[7..], &ZERO, &TAIL[..1], &TAIL[2..]].concat();
    let whole = [&PREFIX[..], &ZERO, &TAIL].concat();
    let expected = check(&whole, &[[0, 8]]).unwrap();
    assert_eq!(check(&exact, &[[0, 8]]).expect("exact explicit LOD"), expected);
    let implicit = [&PREFIX[..5], &PREFIX[7..], &SAMPLE, &TAIL[..1], &TAIL[2..]].concat();
    assert!(check(&implicit, &[[0, 8]]).is_err_and(|e| e.to_string().contains("undefined helpers")));
}

#[test]
fn helper_coordinates_must_reach_every_derivative() {
    let reference = check(&[&PREFIX[..], &SAMPLE, &TAIL].concat(), &[[0, 8]]).unwrap();
    for expand in [PREFIX[6], 0xbefe0a1e] {
        let body = [&PREFIX[..], &TAIL[1..2], &[expand], &SAMPLE, &TAIL].concat();
        assert_eq!(check(&body, &[[0, 8]]).unwrap(), reference);
        let stale = [&PREFIX[..], &TAIL[1..2], &PREFIX[7..8], &[expand], &SAMPLE, &TAIL].concat();
        assert!(check(&stale, &[[0, 8]]).is_err_and(|e| e.to_string().contains("undefined helpers")));
    }
    let delayed = [&PREFIX[..5], &[0x7e120280], &PREFIX[5..], &SAMPLE, &TAIL].concat();
    check(&delayed, &[[0, 8]]).unwrap();
    let clobbered = [&PREFIX[..], &TAIL[1..2], &[0xbe9f0380, 0xbefe0a1e], &SAMPLE, &TAIL].concat();
    assert!(check(&clobbered, &[[0, 8]]).is_err());
}
