use super::*;

/// A constant half-depth plane; the interpreter binds RGBA 12:34:56:78 to map 0.
fn pixel(st: &State, x: i32, efb: [u32; 2]) -> (u32, u32) {
    let c = Config::of(st, 0).expect("drawable");
    let raw: Vec<f32> = [[-1.0, -1.0, -0.5], [1.0, -1.0, -0.5], [-1.0, 1.0, -0.5]]
        .iter()
        .flat_map(|p| raw_vertex(*p, [0, 0, 0, 128]))
        .collect();
    let set = setup::setup(st, &c, Primitive::Triangles, &raw).expect("set up");
    let mut regs = st.regs_words();
    regs.extend(set.records);
    run_pe(&c, &regs, 0, x, 479, efb)
}

fn textured() -> State {
    let (mut st, _) = screen(false);
    st.xf_regs[0x3F] = 1;
    st.xf_regs[0x40] = 5 << 7;
    st.cp[CP_VCD_HI as usize] = 1;
    st.bp[0] |= 1 | 1 << 10;
    st.bp[0x28] = 1 << 6;
    st.bp[0x88] = texture::TF_RGBA8 << 20;
    st.bp[0xC0] = 0xFFF8;
    st.bp[0xC1] |= 1 << 2;
    st.bp[0xF8] = 3 | 2 << 2;
    st.bp[0xF9] = 1;
    st.bp[0xC2] = 0xFFF0;
    st.bp[0xC3] = 7 << 13 | 7 << 10 | 7 << 7;
    st.bp[0x40] = 1 | 7 << 1 | 1 << 4;
    st
}

#[test]
fn gx_gap_z_texture_uses_the_last_enabled_texel_before_swap() {
    let mut st = textured();
    st.bp[0xF4] = 1;
    for (fmt, expected) in [(0, 0x79), (1, 0x7813), (2, 0x123457)] {
        st.bp[0xF5] = 2 << 2 | fmt;
        assert_eq!(pixel(&st, 50, [0; 2]), (0x785634, expected));
    }
    st.bp[0xF5] = 1 << 2 | 2;
    st.bp[0xF4] = 0x800002;
    assert_eq!(pixel(&st, 50, [0; 2]), (0x785634, 0x123457));
}

#[test]
fn gx_gap_z_texture_precedes_fog_and_late_but_not_early_z() {
    let mut st = textured();
    st.bp[0xF5] = 2 << 2;
    st.bp[0xF4] = 0xFFFFFF - 0x78;
    st.bp[0xEE] = 1.0f32.to_bits() >> 12;
    st.bp[0xF1] = 2 << 21 | 1 << 20;
    st.bp[0xF2] = 0xABCDEF;
    for early in [false, true] {
        st.bp[0x43] = u32::from(early) << 6;
        st.bp[0xF3] = 0x3F0000;
        let z = if early { 0x7FFFFF } else { 0xFFFFFF };
        let (color, depth) = pixel(&st, 50, [7, 100]);
        assert_eq!((color, depth), (0xABCDEF, z));
        let overlay = pe_pixel([3, 0x18, 0, 0], [1; 4], [color, depth], (50, 50));
        assert_eq!(overlay.0, if early { color } else { 0x010101 });
        st.bp[0xF3] = 0;
        assert_eq!(pixel(&st, 50, [7, 100]), (7, if early { z } else { 100 }));
    }
}
