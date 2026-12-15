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

#[test]
fn gx_gap_tev_wraps_separate_destinations_before_alpha_test() {
    let (mut st, _) = screen(false);
    st.bp[0xC0] = 0xFFF2 | 2 << 22;
    st.bp[0xC1] = 7 << 13 | 7 << 10 | 7 << 7 | 1 << 4 | 3 << 22;
    st.bp[0xE3] = 256 << 12 | 511;
    for (a, expected) in [(0x7FF, 255), (256, 0), (511, 255)] {
        st.bp[0xE2] = 0x7FF | a << 12;
        st.bp[0xF3] = 7 << 19 | 2 << 16 | expected;
        assert_eq!(pixel(&st, 50, [7, 0]).0, 0xFF00FF);
    }
    st.bp[0xC0] |= 1 << 19;
    assert_eq!(pixel(&st, 50, [7, 0]).0, 0x00FFFF);
}

#[test]
fn gx_gap_tev_only_rejects_live_raster_and_konst_selectors() {
    let (mut st, _) = screen(false);
    st.bp[0x28] = 1 << 7;
    st.bp[0xF6] = 8 << 4 | 12 << 9;
    st.bp[0xC0] = 0xFFFC;
    st.bp[0xC1] = 7 << 13 | 7 << 10 | 7 << 7 | 7 << 4;
    assert_eq!(pixel(&st, 50, [0; 2]).0, 0xFFFFFF);
    for (reg, mask) in [(0xC0, 6), (0xC0, 2), (0xC1, 2 << 4), (0xC1, 1 << 4)] {
        st.bp[reg] ^= mask;
        let c = Config::of(&st, 0).expect("configured");
        assert!(shader::fragment(&c, shader::Pe::Interlock).is_err());
        st.bp[reg] ^= mask;
    }
    st.bp[0xC1] = 5 << 13 | 6 << 10 | 7 << 7 | 7 << 4 | 3 << 16;
    assert_eq!(pixel(&st, 50, [0; 2]).0, 0xFFFFFF);
}

#[test]
fn gx_gap_tev_disabled_texture_depends_on_texgen_count_not_prior_sample() {
    let mut st = textured();
    st.bp[0xC2] = 0xFFF8;
    assert_eq!(pixel(&st, 50, [0; 2]).0, 0xFFFFFF);
    let (mut st, _) = screen(false);
    st.bp[0xC0] = 0xFFF8;
    assert_eq!(pixel(&st, 50, [7, 0]).0, 0);
}

#[test]
fn gx_gap_fog_range_interpolates_packed_entries_about_the_biased_center() {
    let (mut st, _) = screen(false);
    st.bp[0x43] = 1;
    st.bp[0xF2] = 0xFFFFFF;
    st.bp[0xEF] = 0xFFFFFF;
    st.bp[0xE9..=0xED].copy_from_slice(&[
        64 << 12 | 96,
        48 << 12 | 128,
        16 << 12 | 64,
        56 << 12 | 32,
        80 << 12 | 48,
    ]);
    for ortho in [false, true] {
        let a = if ortho { 0.5f32 } else { 0.125 };
        st.bp[0xEE] = a.to_bits() >> 12;
        st.bp[0xF1] = 2 << 21 | u32::from(ortho) << 20 | 0.0625f32.to_bits() >> 12;
        st.bp[0xE8] = 342 + 200;
        let plain = pixel(&st, 40, [0; 2]).0;
        st.bp[0xE8] |= 1 << 10;
        assert_eq!(pixel(&st, 200, [0; 2]).0, plain);
        for (x, k) in [(40, 40.0), (360, 40.0), (520, 64.0), (600, 64.0)] {
            let offset = (x - 200) as f32 / 320.0;
            let k = k / 64.0;
            let ze = if ortho {
                a * (8_388_607.0 / 16_777_215.0)
            } else {
                a * 16_777_215.0 / 8_388_608.0
            };
            let fog = ze * ((offset * offset + k * k).sqrt() / k) - 0.0625;
            let six = ((fog * 256.0) as u32 * 255) >> 10;
            let want = six << 18 | six << 12 | six << 6 | 32;
            assert_eq!(pixel(&st, x, [0; 2]).0, want, "ortho {ortho}, x {x}");
        }
    }
}

#[test]
fn gx_gap_z_texture_and_range_fog_validate_together() {
    let mut st = textured();
    st.bp[0xF5] = 1 << 2 | 2;
    st.bp[0xF1] = 2 << 21;
    st.bp[0xE8] = 1 << 10;
    let c = Config::of(&st, 0).expect("drawable");
    for pe in [
        shader::Pe::Interlock,
        shader::Pe::Fetch,
        shader::Pe::Ordered,
    ] {
        let words = shader::fragment(&c, pe).expect("fragment program");
        if !validates("ztexture-fog-range", &words) {
            eprintln!("spirv-val not on PATH: generated, not validated");
        }
    }
}
