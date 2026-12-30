use super::{LOADS, PREFIX, SAMPLE, TAIL, lower_pixel_images};
use crate::lower::{Options, Stage};

fn options() -> Options {
    let mut o = Options::graphics(Stage::Pixel, 2, 2);
    o.float_mode = 0xc0;
    o.ieee = false;
    o.dx10_clamp = Some(true);
    o.wave64 = true;
    o.color_format = 4;
    o.combined_sampler = true;
    o
}

fn lower(parts: &[&[u32]]) -> Result<Vec<u32>, String> {
    lower_pixel_images(&parts.concat(), &options(), &LOADS, &[[0, 8]]).map_err(|e| e.to_string())
}

#[test]
fn sampled_exec_save_ends_both_user_words() {
    let run = |save: u32, body: &[u32]| {
        let mut prefix = PREFIX;
        prefix[5] = 0xbe80_047e | save << 16;
        let mut tail = TAIL;
        tail[1] = 0xbefe_0400 | save;
        lower(&[&prefix, body, &SAMPLE, &tail])
    };
    let reference = run(30, &[]).unwrap();
    assert_eq!(
        run(0, &[]).expect("both user words dead after last load"),
        reference
    );
    for r in [0, 1] {
        let read = 0x7e04_0200 | r;
        let arm = [0xbf06_8008, 0xbf85_0001, read];
        let cycle = [0xbe86_0385, read, 0x8086_8106, 0xbf07_8206, 0xbf85_fffc];
        for body in [&[read][..], &arm, &cycle] {
            run(30, body).expect("user input is still scalar without alias");
            assert!(run(0, body).unwrap_err().contains("wave-dependent operand"));
        }
        assert!(run(0, &[0xbe80_0380 | r << 16]).is_err());
    }
    assert!(run(1, &[]).is_err());
    let mut early = PREFIX;
    early[5] = 0xbe80_047e;
    early[..6].rotate_right(1);
    let mut tail = TAIL;
    tail[1] = 0xbefe_0400;
    let mut loads = LOADS;
    for load in &mut loads {
        load.site += 1;
    }
    let o = options();
    assert!(
        lower_pixel_images(
            &[&early[..], &SAMPLE, &tail].concat(),
            &o,
            &loads,
            &[[0, 8]]
        )
        .is_err()
    );
}
