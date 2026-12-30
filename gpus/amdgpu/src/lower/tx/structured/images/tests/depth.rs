use super::{LOADS, PREFIX, SAMPLE, TAIL, check};
use crate::lower::{Options, Stage, lower_pixel_material};

#[test]
fn sampled_mrtz_tracks_both_sides_of_select() {
    let mut options = Options::graphics(Stage::Pixel, 2, 2);
    options.float_mode = 0xc0;
    options.ieee = false;
    options.wave64 = true;
    options.color_format = 4;
    options.combined_sampler = true;
    let shader = |value| {
        [
            &PREFIX[..],
            &SAMPLE,
            &TAIL[..1],
            &[0x7c0808f0, 0x7e1402ff, value, 0x02141504],
            &TAIL[1..4],
            &[0xf8000081, 10],
            &TAIL[4..],
        ]
        .concat()
    };
    let valid = shader(0x3e800000);
    let (_, _, _, unit) = lower_pixel_material(&valid, &options, &LOADS, &[[0, 8]])
        .expect("MRTZ sample or bounded literal");
    assert!(unit);
    assert!(check(&valid, &[[0, 8]]).is_err());
    for bits in [0x7fc01234, 0xbf800000, 0x3f800001, 1, 0x80000000] {
        let bad = shader(bits);
        let error = lower_pixel_material(&bad, &options, &LOADS, &[[0, 8]]).unwrap_err();
        assert!(error.to_string().contains("unbounded MRTZ"), "{error}");
    }
}
