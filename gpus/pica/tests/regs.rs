//! The register-state model: command-list writes (masks, consecutive
//! mode, padding), table FIFOs and field decoding.

use relift_gpu_pica::frag::Config;
use relift_gpu_pica::regs::{Regs, id};

fn header(r: u16, mask: u32, extra: u32, seq: bool) -> u32 {
    u32::from(r) | mask << 16 | extra << 20 | u32::from(seq) << 31
}

/// Combiner 0 written as one consecutive five-word command, combiner 5
/// with single writes, one of them byte-masked.
#[test]
fn combiner_registers() {
    let mut r = Regs::default();
    let list = [
        0x00e4_0f03,
        header(id::TEXENV[0], 0xf, 4, true),
        0x0021_0c51,
        0x0009_0004,
        0x11223344,
        0x0002_0001,
        0x0000_00ff,
        header(id::TEXENV[5] + 2, 0xf, 0, false),
        0x0008_0000,
        header(id::TEXENV[5] + 2, 0x4, 0, false),
    ];
    r.run(&list);
    let s = r.frag();
    let c = s.combiners[0];
    assert_eq!(c.rgb_src, [3, 0, 15]);
    assert_eq!(c.alpha_src, [4, 14, 0]);
    assert_eq!(c.rgb_op, [1, 5, 12]);
    assert_eq!(c.alpha_op, [0, 1, 2]);
    assert_eq!(c.rgb_func, 4);
    assert_eq!(c.alpha_func, 9);
    assert_eq!(c.color, [0x44, 0x33, 0x22, 0x11]);
    assert_eq!((c.rgb_scale, c.alpha_scale), (1, 2));
    assert_eq!(c.words(), [list[0], list[2], list[3], list[4], list[5]]);
    assert_eq!(s.combiners[5].rgb_func, 0xf);
    assert_eq!(s.combiners[5].alpha_func, 8);
}

/// TEXENV_UPDATE_BUFFER shared by fog (mask 0x5) and the buffer masks
/// (mask 0x2).
#[test]
fn buffer_fog_alpha() {
    let mut r = Regs::default();
    r.write(id::TEXENV_UPDATE_BUFFER, 0x0001_0005, 0x5);
    r.write(id::TEXENV_UPDATE_BUFFER, 0x0000_a500, 0x2);
    r.write(id::TEXENV_BUFFER_COLOR, 0x80706050, 0xf);
    r.write(id::FOG_COLOR, 0x00332211, 0xf);
    r.write(id::FOG_LINEAR_SLOPE, 0xf800, 0xf);
    r.write(id::FOG_LINEAR_OFFSET, 0x0800, 0xf);
    r.write(id::FRAGOP_ALPHA_TEST, 0x0000_8051, 0xf);
    let s = r.frag();
    assert_eq!(s.buffer.rgb_update, 5);
    assert_eq!(s.buffer.alpha_update, 0xa);
    assert_eq!(s.buffer.color, [0x50, 0x60, 0x70, 0x80]);
    assert_eq!(s.fog.mode, 5);
    assert!(s.fog.z_flip);
    assert!(!s.fog.density_source);
    assert_eq!(s.fog.color, [0x11, 0x22, 0x33]);
    assert_eq!((s.fog.linear_slope, s.fog.linear_offset), (0xf800, 0x0800));
    assert!(s.alpha_test.enabled);
    assert_eq!(s.alpha_test.func, 5);
    assert_eq!(s.alpha_test.reference, 0x80);
}

/// The fog table fills from FOG_LUT_INDEX and advances on every write of
/// a data register (here nine writes of DATA0 in one command).
#[test]
fn fog_lut_fifo() {
    let mut r = Regs::default();
    let mut list = vec![10, header(id::FOG_LUT_INDEX, 0xf, 0, false)];
    let vals: Vec<u32> = (0..9).map(|i| 0x1000_0000 | i << 13 | i).collect();
    list.push(vals[0]);
    list.push(header(id::FOG_LUT_DATA, 0xf, 8, false));
    list.extend(&vals[1..]);
    r.run(&list);
    for (i, v) in vals.iter().enumerate() {
        assert_eq!(r.fog_lut[10 + i], v & 0xff_ffff);
    }
    assert_eq!(r.fog_lut[9], 0);
    assert_eq!(r.fog_lut[19], 0);
    assert_eq!(r.get(id::FOG_LUT_INDEX), 19);
}

/// Lighting table writes go to table bits 8-12 of LIGHTING_LUT_INDEX at
/// its index, which wraps inside the table.
#[test]
fn lighting_registers() {
    let mut r = Regs::default();
    r.write(id::LIGHTING_LUT_INDEX, 6 << 8 | 254, 0xf);
    for v in [0x00a_123, 0x00b_456, 0x00c_789] {
        r.write(id::LIGHTING_LUT_DATA + 3, v, 0xf);
    }
    assert_eq!(r.light_lut[6 * 256 + 254], 0x00a_123);
    assert_eq!(r.light_lut[6 * 256 + 255], 0x00b_456);
    assert_eq!(r.light_lut[6 * 256], 0x00c_789);
    let l3 = id::LIGHT + 0x30;
    r.write(l3, 0x0ff0_0401, 0xf);
    r.write(l3 + 2, 0x0010_0802, 0xf);
    r.write(l3 + 4, 0x3c00_bc00, 0xf);
    r.write(l3 + 5, 0x4000, 0xf);
    r.write(l3 + 6, 0x0800_1800, 0xf);
    r.write(l3 + 9, 0b1011, 0xf);
    r.write(l3 + 10, 0xf_ffff, 0xf);
    r.write(id::LIGHTING_ENABLE0, 1, 0xf);
    r.write(id::LIGHTING_NUM_LIGHTS, 3, 0xf);
    r.write(id::LIGHTING_CONFIG0, 0x8000_0094, 0xf);
    r.write(id::LIGHTING_CONFIG1, 1 << 17 | 1 << 22, 0xf);
    r.write(id::LIGHTING_LUTINPUT_ABS, 1 << 5, 0xf);
    r.write(id::LIGHTING_LUTINPUT_SELECT, 0x0500_0012, 0xf);
    r.write(id::LIGHTING_LUTINPUT_SCALE, 0x0700_0006, 0xf);
    r.write(id::LIGHTING_LIGHT_PERMUTATION, 0x7654_3210, 0xf);
    r.write(id::LIGHTING_AMBIENT, 0x0030_0c03, 0xf);
    let s = r.frag();
    let l = &s.lighting;
    let lt = l.lights[3];
    assert_eq!(lt.specular0, [0xff, 0x01, 0x01]);
    assert_eq!(lt.diffuse, [0x01, 0x02, 0x02]);
    assert_eq!(lt.position, [0xbc00, 0x3c00, 0x4000]);
    assert_eq!(lt.spot_direction, [0x1800, 0x0800, 0]);
    assert!(lt.directional && lt.two_sided && !lt.geometric0 && lt.geometric1);
    assert_eq!(lt.atten_bias, 0xf_ffff);
    assert!(l.enabled);
    assert_eq!(l.num_lights, 4);
    assert_eq!(l.environment(), 9);
    assert_eq!(l.fresnel(), 1);
    assert!(l.lut_enabled(0) && !l.lut_enabled(1) && !l.lut_enabled(6) && l.lut_enabled(3));
    assert!(!l.lut_input_raw(0) && l.lut_input_raw(1));
    assert_eq!((l.lut_input(0), l.lut_input(1), l.lut_input(6)), (2, 1, 5));
    assert_eq!((l.lut_scale(0), l.lut_scale(6)), (6, 7));
    assert_eq!(l.permutation, [0, 1, 2, 3, 4, 5, 6, 7]);
    assert_eq!(l.ambient, [3, 3, 3]);
    assert_eq!(l.lut_entry(6, 255), (0x456, 0x0b));
}

#[test]
fn texture_units() {
    let mut r = Regs::default();
    r.write(
        id::TEXUNIT_CONFIG,
        1 | 4 | 1 << 10 | 2 << 8 | 1 << 13 | 1 << 12,
        0xf,
    );
    let b = id::TEXUNIT_BASE[0];
    r.write(b, 0xff00_80ff, 0xf);
    r.write(b + 1, 0x0080_0040, 0xf);
    r.write(
        b + 2,
        1 << 28 | 1 << 24 | 3 << 12 | 2 << 8 | 2 << 4 | 6,
        0xf,
    );
    r.write(b + 3, 5 << 24 | 9 << 16 | 0x1ff0, 0xf);
    r.write(b + 4, 0x0300_0000, 0xf);
    r.write(b + 9, 0x0300_1000, 0xf);
    r.write(id::TEXUNIT_TYPE[0], 0xc, 0xf);
    r.write(id::TEXUNIT_TYPE[2], 0x3, 0xf);
    r.write(id::TEXUNIT_BASE[2] + 1, 0x0008_0010, 0xf);
    let s = r.frag();
    let t = s.tex[0];
    assert!(t.enabled && !s.tex[1].enabled && s.tex[2].enabled);
    assert_eq!(t.border, [0xff, 0x80, 0x00, 0xff]);
    assert_eq!((t.width, t.height), (128, 64));
    assert!(t.mag_linear && t.min_linear && t.mip_linear);
    assert_eq!((t.etc1_param, t.wrap_t, t.wrap_s, t.kind), (2, 2, 3, 1));
    assert_eq!((t.lod_bias, t.max_level, t.min_level), (0x1ff0, 9, 5));
    assert_eq!(t.addr[0], 0x0300_0000);
    assert_eq!(t.addr[5], 0x0300_1000);
    assert_eq!(t.format, 0xc);
    assert_eq!(s.tex[2].format, 3);
    assert_eq!((s.tex[2].width, s.tex[2].height), (8, 16));
    assert!(s.tex_config.tex3_enabled && s.tex_config.tex2_uses_coord1);
    assert_eq!(s.tex_config.tex3_coords, 2);
}

/// The program key changes with code-shaping fields only.
#[test]
fn config_key() {
    let mut r = Regs::default();
    let k0 = Config::of(&r.frag()).key();
    r.write(id::TEXENV[2] + 3, 0x1234_5678, 0xf);
    r.write(id::FOG_COLOR, 0x00ff_ffff, 0xf);
    r.write(id::FRAGOP_ALPHA_TEST, 0x7f00, 0xf);
    assert_eq!(Config::of(&r.frag()).key(), k0);
    r.write(id::FRAGOP_ALPHA_TEST, 0x7f01, 0xf);
    let k1 = Config::of(&r.frag()).key();
    assert_ne!(k1, k0);
    r.write(id::TEXENV[4] + 4, 1, 0xf);
    let k2 = Config::of(&r.frag()).key();
    assert_ne!(k2, k1);
    r.write(id::TEXENV[4] + 4, 0, 0xf);
    assert_eq!(Config::of(&r.frag()).key(), k1);
}

/// The procedural texture registers as one consecutive six-word command
/// (citro3d's `C3Di_ProcTexUpdate`), and the table FIFO: a selected table
/// and index, nine writes advancing the index, a second table.
#[test]
fn proctex_registers() {
    let mut r = Regs::default();
    let p0 = 3 | 2 << 3 | 6 << 6 | 9 << 10 | 1 << 14 | 1 << 15 | 1 << 16 | 2 << 18 | 0xab << 20;
    let list = [
        p0,
        header(id::PROCTEX, 0xf, 5, true),
        0x3555_0199,
        0x2c00_fe67,
        0x4400_3c00,
        5 | 2 << 3 | 6 << 7 | 0x80 << 11 | 0x3c << 19,
        0xe0c0_8011,
        0,
        0x0000_0405,
        header(id::TEXUNIT_CONFIG, 0xf, 0, false),
    ];
    r.run(&list);
    let s = r.frag();
    assert!(s.tex_config.tex3_enabled);
    assert_eq!(s.tex_config.tex3_coords, 0);
    let p = &s.proctex;
    assert_eq!((p.u_clamp, p.v_clamp), (3, 2));
    assert_eq!((p.rgb_func, p.alpha_func), (6, 9));
    assert!(p.separate_alpha && p.noise);
    assert_eq!((p.u_shift, p.v_shift), (1, 2));
    assert_eq!(p.lod_bias, 0x3cab);
    assert_eq!((p.u_amp, p.u_phase), (0x0199, 0x3555));
    assert_eq!((p.v_amp, p.v_phase), (0xfe67, 0x2c00));
    assert_eq!((p.u_freq, p.v_freq), (0x3c00, 0x4400));
    assert_eq!((p.min_filter, p.min_lod, p.max_lod), (5, 2, 6));
    assert_eq!(p.width, 0x80);
    assert_eq!(p.offset, [0x11, 0x80, 0xc0, 0xe0]);
    let c = Config::of(&s);
    assert!(c.tex_enabled[3]);
    assert_eq!(c.proctex.filter, 5);
    assert!(c.proctex.linear());

    let mut list = vec![4 << 8 | 250, header(id::PROCTEX_LUT, 0xf, 0, false)];
    list.push(0x1000_0000);
    list.push(header(id::PROCTEX_LUT_DATA, 0xf, 7, true));
    list.extend((1..8).map(|i| 0x1000_0000 | i));
    list.push(0);
    list.extend([0x1000_0008, header(id::PROCTEX_LUT_DATA, 0xf, 0, false)]);
    list.extend([2 << 8 | 127, header(id::PROCTEX_LUT, 0xf, 0, false)]);
    list.extend([0xabc_def, header(id::PROCTEX_LUT_DATA + 3, 0xf, 0, false)]);
    let mut r = Regs::default();
    r.run(&list);
    let lut = &r.frag().proctex.luts;
    for i in 0..6u32 {
        assert_eq!(lut[4 * 256 + 250 + i as usize], 0x1000_0000 | i);
    }
    for i in 6..9u32 {
        assert_eq!(
            lut[4 * 256 + (i - 6) as usize],
            0x1000_0000 | i,
            "index wraps in 8 bits"
        );
    }
    assert_eq!(lut[2 * 256 + 127], 0xabc_def);
    assert_eq!(r.get(id::PROCTEX_LUT), 2 << 8 | 128);
}
