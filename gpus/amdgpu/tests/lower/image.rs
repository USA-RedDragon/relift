//! Images: IMAGE_LOAD, IMAGE_STORE and IMAGE_SAMPLE(_LZ, _L) on linear
//! 1D and 2D surfaces that a 256-bit T# describes (ISA §8.2.6: base
//! address bits 47:8, format, width and height less one, DST_SEL, type;
//! the row pitch less one in bits 141 and 140:128, as gfx10.3 reads it for
//! a linear surface), with a point-sampling S# (§8.2.7). The texels lie in
//! the known-answer memory window.

use crate::common::*;
use relift_gpu_amdgpu::lower::{LowerError, fault};
use relift_gpu_nv::spirv::norm_f32;

#[test]
fn ps5_sample_bias_decode_measured_forms() {
    use relift_gpu_amdgpu::lower::{Lower, Options, Stage};
    use relift_gpu_amdgpu::{Decode, Error, Isa};

    for nsa in 0..=3 {
        for mask in 0..=15 {
            let words = [
                0xf094_0009 | mask << 8 | nsa << 1,
                0x0040_0806,
                0x0706,
                0,
                0,
            ];
            let admitted = match nsa {
                0 => matches!(mask, 1 | 3 | 7 | 10 | 15),
                1 => matches!(mask, 1 | 7 | 8 | 15),
                _ => false,
            };
            let inst = Isa::Ps5.decode(&words);
            assert!(matches!(
                Isa::Gfx10_3.decode(&words),
                Err(Error::UnknownMimg { opcode: 165, .. })
            ));
            if !admitted {
                assert!(matches!(inst, Err(Error::UnknownMimg { opcode: 165, .. })));
                continue;
            }
            let inst = inst.unwrap();
            assert_eq!(inst.name(), "IMAGE_SAMPLE_B");
            assert_eq!(inst.op().opcode, 165);
            assert_eq!(inst.field("OP"), Some(165));
            assert_eq!(inst.words(), 2 + nsa as usize);
            assert_eq!(inst.field("VADDRA"), (nsa == 1).then_some(6));
            assert_eq!(inst.field("VADDRB"), (nsa == 1).then_some(7));
            for bit in [3, 4, 5, 6, 7, 12, 13, 14, 15, 16, 17, 25]
                .into_iter()
                .chain(58..64)
                .chain(if nsa == 1 { 80..96 } else { 80..80 })
            {
                let mut bad = words;
                bad[bit / 32] ^= 1 << (bit % 32);
                assert!(
                    matches!(
                        Isa::Ps5.decode(&bad),
                        Err(Error::UnknownMimg { opcode: 165, .. })
                    ),
                    "bit {bit}"
                );
            }
            if nsa == 1 {
                assert!(matches!(
                    Isa::Ps5.decode(&words[..2]),
                    Err(Error::Truncated { needed: 3, have: 2 })
                ));
            }
            for stage in [
                Stage::Vertex,
                Stage::Compute,
                Stage::Geometry,
                Stage::Hull,
                Stage::Domain,
            ] {
                let why = Isa::Ps5
                    .lower(&[inst], &Options::graphics(stage, 0, 0))
                    .unwrap_err()
                    .to_string();
                assert!(
                    why.contains("MIMG opcode 165") && why.contains("pixel stage"),
                    "{why}"
                );
            }
        }
    }
}

#[test]
fn ps5_sample_bias_uses_implicit_lod_and_packs_mask_in_channel_order() {
    use relift_gpu_amdgpu::lower::{Lower, Options, Stage};
    use relift_gpu_amdgpu::{Decode, Isa};
    use relift_gpu_nv::spirv::op;

    let mut options = Options::graphics(Stage::Pixel, 15, 0x302);
    options.color_format = 4;
    options.float_mode = 0xc0;
    options.ieee = false;
    options.combined_sampler = true;
    let lower = |mask: u32, nsa: bool, bias: u32, live_bias: bool| {
        let mut words = vec![0xbe90_047e, 0xbefe_0a7e];
        if live_bias {
            words.push(0x7e00_020e | bias << 17);
        }
        words.extend([
            0x100c_040c,
            0x100e_060d,
            0x1012_040c,
            0x1014_040c,
            0x1016_040c,
        ]);
        words.extend([
            0xf094_0009 | mask << 8 | u32::from(nsa) << 1,
            0x0040_0800 | bias,
        ]);
        if nsa {
            words.push(0x0606);
        }
        words.extend([
            0xbf8c_3f70,
            0xbefe_0410,
            0x5e00_1308,
            0x5e02_170a,
            0xf800_1c0f,
            0xffff_0100,
            0xbf81_0000,
        ]);
        let program = Isa::Ps5.decode_all(&words).unwrap();
        Isa::Ps5.lower(&program, &options)
    };
    for (mask, nsa) in [
        (1, true),
        (7, true),
        (8, true),
        (15, true),
        (1, false),
        (3, false),
        (7, false),
        (10, false),
        (15, false),
    ] {
        let bias = if nsa { 8 } else { 5 };
        let module = lower(mask, nsa, bias, true).unwrap();
        spirv_val(&module);
        let mut words = &module[5..];
        let mut sample = None;
        let mut extracts = Vec::new();
        while !words.is_empty() {
            let (i, rest) = words.split_at((words[0] >> 16) as usize);
            match i[0] as u16 {
                op::IMAGE_SAMPLE_IMPLICIT_LOD => {
                    assert_eq!(sample, None);
                    assert_eq!(i.len(), 7);
                    assert_eq!(i[5], 1);
                    sample = Some(i[2]);
                }
                op::IMAGE_SAMPLE_EXPLICIT_LOD => panic!("explicit LOD"),
                op::COMPOSITE_EXTRACT if Some(i[3]) == sample => extracts.push(i[4]),
                _ => {}
            }
            words = rest;
        }
        assert!(sample.is_some());
        assert_eq!(
            extracts,
            (0..4).filter(|c| mask & (1 << c) != 0).collect::<Vec<_>>()
        );
        assert!(lower(mask, nsa, bias, false).is_err());
    }
}

#[test]
fn ps5_ordinary_point_sample_preserves_derivatives() {
    use relift_gpu_amdgpu::lower::{Lower, Options, Stage};
    use relift_gpu_amdgpu::{Decode, Isa};
    use relift_gpu_nv::spirv::op;
    let code = [
        0xbe90_047e,
        0xbefe_0a7e,
        0x100c_040c,
        0x100e_060d,
        0xf080_0f08,
        0x0040_0806,
        0xbf8c_3f70,
        0xbefe_0410,
        0x5e00_1308,
        0x5e02_170a,
        0xf800_1c0f,
        0xffff_0100,
        0xbf81_0000,
    ];
    let mut options = Options::graphics(Stage::Pixel, 15, 0x302);
    options.color_format = 4;
    options.float_mode = 0xc0;
    options.ieee = false;
    options.combined_sampler = true;
    let program = Isa::Ps5.decode_all(&code).unwrap();
    let spv = Isa::Ps5.lower(&program, &options).unwrap();
    spirv_val(&spv);
    let mut words = &spv[5..];
    let mut samples = Vec::new();
    while !words.is_empty() {
        let (i, next) = words.split_at((words[0] >> 16) as usize);
        if matches!(
            i[0] as u16,
            op::IMAGE_SAMPLE_IMPLICIT_LOD | op::IMAGE_SAMPLE_EXPLICIT_LOD
        ) {
            samples.push(i[0] as u16);
        }
        words = next;
    }
    assert_eq!(samples, [op::IMAGE_SAMPLE_IMPLICIT_LOD]);
}

#[test]
fn unknown_mimg_reports_split_opcode_and_flags() {
    use relift_gpu_amdgpu::{Decode, Isa};

    let mut words = mimg(160, 5, 9, true, [3, 8, 2, 4]);
    words[0] |= (1 << 7) | (1 << 15) | (1 << 17) | (1 << 25);
    words[1] |= 1 << 30;
    for isa in [Isa::Ps5, Isa::Gfx10_3] {
        assert_eq!(
            isa.decode(&words).unwrap_err().to_string(),
            "unknown MIMG opcode 160: NSA=0 DIM=5 DLC=1 DMASK=9 UNRM=1 GLC=0 DA=0 R128=1 TFE=0 LWE=1 SLC=1 A16=1 D16=0"
        );
        words[0] &= !1;
        assert_eq!(isa.decode(&words).unwrap().name(), "IMAGE_SAMPLE");
        words[0] |= 1;
    }
}

#[test]
fn ps5_sample_160_is_limited_to_measured_pixel_forms() {
    use relift_gpu_amdgpu::lower::{Lower, Options, Stage};
    use relift_gpu_amdgpu::{Decode, Isa};

    assert!(
        Isa::Ps5
            .decode(&mimg(160, 1, 0, false, [6, 8, 0, 2]))
            .is_err()
    );
    for mask in 1..=15 {
        let words = mimg(160, 1, mask, false, [6, 8, 0, 2]);
        let inst = Isa::Ps5.decode(&words).unwrap();
        assert_eq!(inst.name(), "IMAGE_SAMPLE");
        assert_eq!(inst.field("OP"), Some(160));
        assert_eq!(inst.op().opcode, 160);
        assert!(Isa::Gfx10_3.decode(&words).is_err());
        for stage in [
            Stage::Compute,
            Stage::Vertex,
            Stage::Geometry,
            Stage::Hull,
            Stage::Domain,
        ] {
            let options = Options::graphics(stage, 0, 0);
            let why = Isa::Ps5.lower(&[inst], &options).unwrap_err().to_string();
            assert!(
                why.contains("MIMG opcode 160:") && why.contains("DIM=1"),
                "{why}"
            );
        }
        for bit in [2, 3, 4, 6, 7].into_iter().chain(12..18).chain([25, 63]) {
            let mut bad = words.clone();
            bad[bit / 32] ^= 1 << (bit % 32);
            let why = Isa::Ps5.decode(&bad).unwrap_err().to_string();
            assert!(why.contains("MIMG opcode 160:"), "{bit}: {why}");
        }
    }
}

#[test]
fn ps5_a16_array_rg_only_accepts_measured_masks() {
    use relift_gpu_amdgpu::{Decode, Error, Isa};

    for nsa in [0, 1] {
        let sample = [0xf080_0329 | nsa << 1, 0x4040_0806, 4];
        let inst = Isa::Ps5.decode(&sample).unwrap();
        assert_eq!(inst.words(), 2 + nsa as usize);
        assert_eq!(inst.field("VADDRA"), (nsa == 1).then_some(4));
        assert!(Isa::Gfx10_3.decode(&sample).is_err());
        let refuse = |bad: [u32; 3]| {
            assert!(matches!(
                Isa::Ps5.decode(&bad),
                Err(Error::UnknownMimg { opcode: 160, .. })
            ));
        };
        for mask in 0..=15 {
            if mask != 3 && !(nsa == 1 && mask == 7) {
                let mut bad = sample;
                bad[0] = (bad[0] & !0xf00) | mask << 8;
                refuse(bad);
            }
        }
        for bit in [2, 7, 12, 13, 14, 15, 16, 17, 25, 58, 59, 60, 61, 63] {
            let mut bad = sample;
            bad[bit / 32] ^= 1 << (bit % 32);
            refuse(bad);
        }
        if nsa == 1 {
            refuse([sample[0], sample[1], 0x104]);
        }
    }
}

#[test]
fn ps5_a16_nsa_array_reads_the_low_layer_half_of_the_extension_register() {
    use relift_gpu_amdgpu::lower::{Lower, Options, Stage};
    use relift_gpu_amdgpu::{Decode, Error, Isa};
    use relift_gpu_nv::spirv::{glsl, op};

    let sample = [0xf080_072b, 0x4040_0806, 4];
    let inst = Isa::Ps5.decode(&sample).unwrap();
    assert_eq!(inst.words(), 3);
    assert_eq!(inst.field("VADDRA"), Some(4));
    assert!(Isa::Gfx10_3.decode(&sample).is_err());
    for bit in [1, 2, 4, 8, 11, 12, 16, 17, 25, 58, 60, 63, 72, 80] {
        let mut bad = sample;
        bad[bit / 32] ^= 1 << (bit % 32);
        assert!(matches!(
            Isa::Ps5.decode(&bad),
            Err(Error::UnknownMimg { opcode: 160, .. })
        ));
    }

    let mut options = Options::graphics(Stage::Pixel, 15, 0x302);
    options.color_format = 4;
    options.float_mode = 0xc0;
    options.ieee = false;
    options.combined_sampler = true;
    let lower = |layer: u32, pack: u32| {
        let code = [
            0xbe90_047e,
            0xbefe_0a7e,
            0x100c_040c,
            0x100e_060d,
            0x5e0c_0f06,
            0x7e0a_020e,
            0x7e0e_020c,
            pack,
            0x1016_040e,
            sample[0],
            sample[1],
            layer,
            0xbf8c_3f70,
            0xbefe_0410,
            0x5e00_1308,
            0x5e02_170a,
            0xf800_1c0f,
            0xffff_0100,
            0xbf81_0000,
        ];
        Isa::Ps5.lower(&Isa::Ps5.decode_all(&code).unwrap(), &options)
    };
    let module = lower(4, 0x5e08_0f05).unwrap();
    spirv_val(&module);
    assert!(lower(7, 0x5e08_0f05).is_err());
    assert!(lower(4, 0x5e08_0d07).is_err());
    let mut words = &module[5..];
    let mut unpack = Vec::new();
    let mut color = None;
    let mut channels = Vec::new();
    let mut array = false;
    while !words.is_empty() {
        let (i, rest) = words.split_at((words[0] >> 16) as usize);
        match i[0] as u16 {
            op::TYPE_IMAGE if i[3..6] == [1, 0, 1] => array = true,
            op::EXT_INST if i[4] == glsl::UNPACK_HALF_2X16 => unpack.push(i[2]),
            op::IMAGE_SAMPLE_IMPLICIT_LOD => color = Some(i[2]),
            op::COMPOSITE_EXTRACT if Some(i[3]) == color => channels.push(i[4]),
            op::COMPOSITE_EXTRACT if unpack.get(1) == Some(&i[3]) => assert_eq!(i[4], 0),
            _ => {}
        }
        words = rest;
    }
    assert!(array && color.is_some());
    assert_eq!(unpack.len(), 2);
    assert_eq!(channels, [0, 1, 2]);
}

#[test]
fn ps5_a16_point_reads_both_halves_of_one_proven_register() {
    use relift_gpu_amdgpu::lower::{Lower, Options, Stage};
    use relift_gpu_amdgpu::{Decode, Error, Isa};
    use relift_gpu_nv::spirv::op;

    let mut options = Options::graphics(Stage::Pixel, 15, 0x302);
    options.color_format = 4;
    options.float_mode = 0xc0;
    options.ieee = false;
    options.combined_sampler = true;
    let lower = |pack, sample: &[u32], options: &Options| {
        let mut words = vec![
            0xbe90_047e,
            0xbefe_0a7e,
            0x100c_040c,
            0x100e_060d,
            pack,
            0x1012_040e,
            0x1014_060e,
            0x1016_040e,
        ];
        words.extend_from_slice(sample);
        words.extend([
            0xbf8c_3f70,
            0xbefe_0410,
            0x5e00_1308,
            0x5e02_170a,
            0xf800_1c0f,
            0xffff_0100,
            0xbf81_0000,
        ]);
        Isa::Ps5.lower(&Isa::Ps5.decode_all(&words).unwrap(), options)
    };
    for mask in 1..=15 {
        let sample = [0xf080_0009 | mask << 8, 0x4040_08ff];
        let inst = Isa::Ps5.decode(&sample).unwrap();
        assert_eq!(inst.field("OP"), Some(160));
        assert_eq!(inst.field("A16"), Some(1));
        assert_eq!(inst.field("D16"), Some(0));
        assert!(Isa::Gfx10_3.decode(&sample).is_err());
        let module = lower(0x5ffe_0f06, &sample, &options).unwrap();
        spirv_val(&module);
        let mut words = &module[5..];
        let mut color = None;
        let mut channels = Vec::new();
        while !words.is_empty() {
            let (inst, rest) = words.split_at((words[0] >> 16) as usize);
            match inst[0] as u16 {
                op::IMAGE_SAMPLE_IMPLICIT_LOD => color = Some(inst[2]),
                op::COMPOSITE_EXTRACT if Some(inst[3]) == color => channels.push(inst[4]),
                _ => {}
            }
            words = rest;
        }
        assert_eq!(
            channels,
            (0..4).filter(|c| mask & (1 << c) != 0).collect::<Vec<_>>()
        );
        for pack in [0x5ffe_0b06, 0x5ffe_0f05, 0x100c_040c] {
            assert!(
                lower(pack, &sample, &options)
                    .unwrap_err()
                    .to_string()
                    .contains("point texture")
            );
        }
        for bit in [2, 3, 4, 6, 7].into_iter().chain(12..18).chain([25, 63]) {
            let mut bad = sample;
            bad[bit / 32] ^= 1 << (bit % 32);
            assert!(matches!(
                Isa::Ps5.decode(&bad),
                Err(Error::UnknownMimg { opcode: 160, .. })
            ));
        }
        let nsa = [sample[0] | 2, sample[1], 7];
        assert!(matches!(
            Isa::Ps5.decode(&nsa),
            Err(Error::UnknownMimg { opcode: 160, .. })
        ));
        for stage in [
            Stage::Compute,
            Stage::Vertex,
            Stage::Geometry,
            Stage::Hull,
            Stage::Domain,
        ] {
            assert!(
                Isa::Ps5
                    .lower(&[inst], &Options::graphics(stage, 0, 0))
                    .is_err()
            );
        }
    }
}

#[test]
fn ps5_red_sample_preserves_three_live_registers() {
    use relift_gpu_amdgpu::lower::{Lower, Options, Stage};
    use relift_gpu_amdgpu::{Decode, Isa};

    let mut options = Options::graphics(Stage::Pixel, 15, 0x302);
    options.color_format = 4;
    options.float_mode = 0xc0;
    options.ieee = false;
    options.combined_sampler = true;
    let lower = |op, mask, preload| {
        let mut words = vec![0xbe90_047e, 0xbefe_0a7e, 0x100c_040c, 0x100e_060d];
        if preload {
            words.extend([0x1012_040e, 0x1014_060e, 0x1016_040e]);
        }
        words.extend(mimg(op, 1, mask, false, [6, 8, 0, 2]));
        words.extend([
            0xbf8c_3f70,
            0xbefe_0410,
            0x5e00_1308,
            0x5e02_170a,
            0xf800_1c0f,
            0xffff_0100,
            0xbf81_0000,
        ]);
        let program = Isa::Ps5.decode_all(&words).unwrap();
        Isa::Ps5.lower(&program, &options)
    };
    let red = lower(32, 1, true).unwrap();
    assert_eq!(lower(160, 1, true).unwrap(), red);
    assert_ne!(lower(32, 15, true).unwrap(), red);
    assert_eq!(
        lower(32, 15, false).unwrap(),
        lower(160, 15, false).unwrap()
    );
    for op in [32, 160] {
        assert!(lower(op, 1, false).is_err());
        for mask in 1u32..=15 {
            use relift_gpu_nv::spirv::op;
            let module = lower(op, mask, true).unwrap();
            spirv_val(&module);
            let mut words = &module[5..];
            let mut sample = None;
            let mut extracts = Vec::new();
            while !words.is_empty() {
                let (i, rest) = words.split_at((words[0] >> 16) as usize);
                match i[0] as u16 {
                    op::IMAGE_SAMPLE_IMPLICIT_LOD => sample = Some(i[2]),
                    op::COMPOSITE_EXTRACT if Some(i[3]) == sample => extracts.push(i[4]),
                    _ => {}
                }
                words = rest;
            }
            let expected: Vec<_> = (0..4).filter(|c| mask & (1 << c) != 0).collect();
            assert_eq!(extracts, expected);
            if mask != 15 {
                assert!(lower(op, mask, false).is_err());
            }
        }
    }
}

#[test]
fn ps5_sample_nsa_selects_independent_y_before_writing_the_result() {
    use relift_gpu_amdgpu::lower::{Lower, Options, Stage};
    use relift_gpu_amdgpu::{Decode, Error, Isa};

    let mut options = Options::graphics(Stage::Pixel, 15, 0x302);
    options.color_format = 4;
    options.float_mode = 0xc0;
    options.ieee = false;
    options.combined_sampler = true;
    for mask in 1..=15 {
        let nsa = |op, y| {
            let mut sample = mimg(op, 1, mask, false, [6, 8, 0, 2]);
            sample[0] |= 2;
            sample.push(y);
            sample
        };
        let sample = nsa(160, 9);
        assert!(matches!(
            Isa::Ps5.decode(&sample[..2]),
            Err(Error::Truncated { needed: 3, have: 2 })
        ));
        let inst = Isa::Ps5.decode(&sample).unwrap();
        assert_eq!(inst.words(), 3);
        assert_eq!(inst.field("VADDRA"), Some(9));
        assert_eq!(inst.op().opcode, 160);
        assert!(Isa::Gfx10_3.decode(&sample).is_err());
        assert!(matches!(
            Isa::Ps5.decode(&nsa(160, 0x109)),
            Err(Error::UnknownMimg { opcode: 160, .. })
        ));
        let lower = |op, y| {
            let mut words = vec![
                0xbe90_047e,
                0xbefe_0a7e,
                0x100c_040c,
                0x1012_060d,
                0x1014_060e,
                0x1016_040e,
            ];
            words.extend(nsa(op, y));
            words.extend([
                0xbf8c_3f70,
                0xbefe_0410,
                0x5e00_1308,
                0x5e02_170a,
                0xf800_1c0f,
                0xffff_0100,
                0xbf81_0000,
            ]);
            Isa::Ps5.lower(&Isa::Ps5.decode_all(&words).unwrap(), &options)
        };
        let module = lower(160, 9).unwrap();
        assert_eq!(module, lower(32, 9).unwrap());
        assert!(lower(160, 7).is_err());
        spirv_val(&module);
    }
}
#[test]
fn ps5_array_contiguous_masks_use_the_third_coordinate() {
    use relift_gpu_amdgpu::lower::{Lower, Options, Stage};
    use relift_gpu_amdgpu::{Decode, Isa};

    let mut options = Options::graphics(Stage::Pixel, 15, 0x302);
    options.color_format = 4;
    options.float_mode = 0xc0;
    options.ieee = false;
    options.combined_sampler = true;
    for mask in 1..=15 {
        let sample = [0xf080_0029 | mask << 8, 0x0040_0806];
        let inst = Isa::Ps5.decode(&sample).unwrap();
        assert_eq!(inst.words(), 2);
        assert!(Isa::Gfx10_3.decode(&sample).is_err());
        let lower = |op: u32, slice| {
            let words = [
                0xbe90_047e,
                0xbefe_0a7e,
                0x100c_040c,
                0x100e_060d,
                slice,
                0x1012_040d,
                0x1014_060e,
                0x1016_040e,
                0xf080_0028 | mask << 8 | (op >> 7),
                0x0040_0806,
                0xbf8c_3f70,
                0xbefe_0410,
                0x5e00_1308,
                0x5e02_170a,
                0xf800_1c0f,
                0xffff_0100,
                0xbf81_0000,
            ];
            Isa::Ps5.lower(&Isa::Ps5.decode_all(&words).unwrap(), &options)
        };
        let module = lower(160, 0x7e10_020e).unwrap();
        assert_eq!(module, lower(32, 0x7e10_020e).unwrap());
        assert!(lower(160, 0x7e08_020e).is_err());
        spirv_val(&module);
    }
}

#[test]
fn ps5_sample_nsa_array_uses_independent_slice_and_compacts_measured_channels() {
    use relift_gpu_amdgpu::lower::{Lower, Options, Stage};
    use relift_gpu_amdgpu::{Decode, Error, Isa};
    use relift_gpu_nv::spirv::op;

    let mut options = Options::graphics(Stage::Pixel, 15, 0x302);
    options.color_format = 4;
    options.float_mode = 0xc0;
    options.ieee = false;
    options.combined_sampler = true;
    let sample = |mask: u32| [0xf080_002b | mask << 8, 0x0040_0806, 0x405];
    for mask in [0, 5, 9, 11, 12, 13, 14, 15] {
        assert!(matches!(
            Isa::Ps5.decode(&sample(mask)),
            Err(Error::UnknownMimg { opcode: 160, .. })
        ));
    }
    let lower = |opcode: u32, mask: u32, regs: u32| {
        let words = [
            0xbe90_047e,
            0xbefe_0a7e,
            0x100c_040c,
            0x100a_060d,
            0x7e08_020e,
            0x1012_040e,
            0x1014_060e,
            0x1016_040e,
            0xf080_002a | mask << 8 | (opcode >> 7),
            0x0040_0806,
            regs,
            0xbf8c_3f70,
            0xbefe_0410,
            0x5e00_1308,
            0x5e02_170a,
            0xf800_1c0f,
            0xffff_0100,
            0xbf81_0000,
        ];
        Isa::Ps5.lower(&Isa::Ps5.decode_all(&words).unwrap(), &options)
    };
    assert_eq!(
        lower(160, 10, 0x405).unwrap(),
        lower(32, 10, 0x405).unwrap()
    );
    for mask in [1, 2, 3, 4, 6, 7, 8, 10] {
        let words = sample(mask);
        let inst = Isa::Ps5.decode(&words).unwrap();
        assert_eq!(inst.words(), 3);
        assert_eq!(inst.field("VADDRA"), Some(5));
        assert_eq!(inst.field("VADDRB"), Some(4));
        assert!(Isa::Gfx10_3.decode(&words).is_err());
        for bit in [2, 6, 7, 12, 13, 14, 15, 16, 17, 25, 62, 63, 80] {
            let mut bad = words;
            bad[bit / 32] ^= 1 << (bit % 32);
            assert!(matches!(
                Isa::Ps5.decode(&bad),
                Err(Error::UnknownMimg { opcode: 160, .. })
            ));
        }
        if mask != 10 {
            let mut reserved = words;
            reserved[1] |= 1 << 26;
            assert!(matches!(
                Isa::Ps5.decode(&reserved),
                Err(Error::UnknownMimg { opcode: 160, .. })
            ));
        }
        let module = lower(160, mask, 0x405).unwrap();
        assert!(lower(160, mask, 0x705).is_err());
        assert!(lower(160, mask, 0x407).is_err());
        spirv_val(&module);
        let mut words = &module[5..];
        let mut array = false;
        let mut texel = None;
        let mut channels = Vec::new();
        while !words.is_empty() {
            let (i, rest) = words.split_at((words[0] >> 16) as usize);
            match i[0] as u16 {
                op::TYPE_IMAGE if i[3..6] == [1, 0, 1] => array = true,
                op::IMAGE_SAMPLE_IMPLICIT_LOD => {
                    assert!(texel.replace(i[2]).is_none());
                    assert_eq!(i.len(), 5);
                }
                op::COMPOSITE_EXTRACT if Some(i[3]) == texel => channels.push(i[4]),
                _ => {}
            }
            words = rest;
        }
        assert!(array && texel.is_some());
        assert_eq!(
            channels,
            (0..4).filter(|c| mask & (1 << c) != 0).collect::<Vec<_>>()
        );
    }
}
const IDENTITY: [u32; 4] = [4, 5, 6, 7];
const R_ONLY: [u32; 4] = [4, 0, 0, 1];

/// A linear T#: `ty` 8 (1D) or 9 (2D).
fn tsharp(base: u32, format: u32, size: [u32; 3], dst: [u32; 4], ty: u32) -> [u32; 8] {
    let [width, height, pitch] = size;
    let (wm, hm, pm) = (width - 1, height - 1, pitch - 1);
    [
        base >> 8,
        format << 20 | (wm & 3) << 30,
        wm >> 2 | hm << 14 | 1 << 31,
        dst[0] | dst[1] << 3 | dst[2] << 6 | dst[3] << 9 | ty << 28,
        pm & 0x1fff | (pm >> 13 & 1) << 13,
        0,
        0,
        0,
    ]
}

/// A point-sampling S#: CLAMP_X and CLAMP_Y, TRUNC_COORD set.
fn ssharp(clamp_x: u32, clamp_y: u32) -> [u32; 4] {
    [clamp_x | clamp_y << 3 | 1 << 27, 0, 0, 0]
}

fn f(x: f32) -> u32 {
    x.to_bits()
}

fn lanes(w: &Wave, from: usize, n: usize, l: usize) -> Vec<u32> {
    w.v[from..from + n].iter().map(|r| r[l]).collect()
}

/// R32 UINT, 4 x 3 texels, pitch 6, at 0x1000: lanes address (l % 5,
/// l / 5), so some fall outside and read zero; DMASK 1 and 0xF (the
/// missing channels from DST_SEL: 0, 0 and integer 1).
#[test]
fn image_load_r32() {
    let mut w = Wave::new();
    for y in 0..3u32 {
        for x in 0..6u32 {
            w.mem[(0x400 + y * 6 + x) as usize] = 0x5000_0000 | y << 8 | x;
        }
    }
    w.s[8..16].copy_from_slice(&tsharp(0x1000, 20, [4, 3, 6], R_ONLY, 9));
    for l in 0..32u32 {
        w.v[0][l as usize] = l % 5;
        w.v[1][l as usize] = l / 5;
    }
    let code = prog(&[
        mimg(0, 1, 1, true, [0, 4, 2, 0]),
        mimg(0, 1, 0xf, true, [0, 8, 2, 0]),
    ]);
    assert_eq!(
        dis(&code[0..2]),
        "image_load v4, v[0:1], s[8:15] dmask:0x1 dim:SQ_RSRC_IMG_2D unorm"
    );
    assert_eq!(
        dis(&code[2..4]),
        "image_load v[8:11], v[0:1], s[8:15] dmask:0xf dim:SQ_RSRC_IMG_2D unorm"
    );
    let w2 = run(&code, &w);
    for l in 0..32u32 {
        let (x, y) = (l % 5, l / 5);
        let inside = x < 4 && y < 3;
        let t = if inside { 0x5000_0000 | y << 8 | x } else { 0 };
        assert_eq!(w2.v[4][l as usize], t, "lane {l}");
        let want = if inside { [t, 0, 0, 1] } else { [0; 4] };
        assert_eq!(lanes(&w2, 8, 4, l as usize), want);
    }
    assert_eq!(w2.fault, 0);
}

/// RGBA8 UNORM with DST_SEL (B, G, R, A) and DMASK 0b1011, and a 1D image.
#[test]
fn image_load_rgba8_and_1d() {
    let mut w = Wave::new();
    for k in 0..16u32 {
        w.mem[(0x400 + k) as usize] = 0x01f0_7f00 ^ k.wrapping_mul(0x1357_9bdf);
    }
    w.s[8..16].copy_from_slice(&tsharp(0x1000, 56, [4, 4, 4], [6, 5, 4, 7], 9));
    w.s[16..24].copy_from_slice(&tsharp(0x1000, 20, [16, 1, 16], R_ONLY, 8));
    for l in 0..32u32 {
        w.v[0][l as usize] = l % 4;
        w.v[1][l as usize] = (l / 4) % 4;
    }
    let code = prog(&[
        mimg(0, 1, 0xb, true, [0, 4, 2, 0]),
        mimg(0, 0, 1, true, [0, 8, 4, 0]),
    ]);
    assert_eq!(
        dis(&code[2..4]),
        "image_load v8, v0, s[16:23] dmask:0x1 dim:SQ_RSRC_IMG_1D unorm"
    );
    let w2 = run(&code, &w);
    for l in 0..32u32 {
        let t = w.mem[(0x400 + (l / 4 % 4) * 4 + l % 4) as usize];
        let ch = |k: u32| norm_f32(t >> (8 * k) & 0xff, 8, false);
        assert_eq!(lanes(&w2, 4, 3, l as usize), [ch(2), ch(1), ch(3)]);
        assert_eq!(w2.v[8][l as usize], w.mem[(0x400 + l % 4) as usize]);
    }
    assert_eq!(w2.fault, 0);
}

/// R32 FLOAT with DMASK 1 and RGBA8 UINT with DMASK 0b0111 (alpha
/// written as zero); writes outside the image are dropped; a value an 8-bit
/// channel cannot hold is reported and its texel left alone.
#[test]
fn image_store_r32_and_rgba8() {
    let exec = 0xefff_ffff;
    let mut w = Wave::new();
    w.s[EXEC_LO as usize] = exec;
    w.s[8..16].copy_from_slice(&tsharp(0x1000, 22, [4, 4, 5], R_ONLY, 9));
    w.s[16..24].copy_from_slice(&tsharp(0x2000, 60, [8, 4, 8], IDENTITY, 9));
    for l in 0..32u32 {
        let lu = l as usize;
        w.v[0][lu] = l % 8;
        w.v[1][lu] = l / 8;
        w.v[4][lu] = f(l as f32 * 1.5);
        w.v[8][lu] = l;
        w.v[9][lu] = 100 + l;
        w.v[10][lu] = if l == 9 { 256 } else { 200 - l };
    }
    for k in 0..0x800 {
        w.mem[0x400 + k] = 0xcccc_cccc;
    }
    let code = prog(&[
        mimg(8, 1, 1, true, [0, 4, 2, 0]),
        mimg(8, 1, 7, true, [0, 8, 4, 0]),
    ]);
    assert_eq!(
        dis(&code[2..4]),
        "image_store v[8:10], v[0:1], s[16:23] dmask:0x7 dim:SQ_RSRC_IMG_2D unorm"
    );
    let w2 = run(&code, &w);
    for l in 0..32u32 {
        let on = exec >> l & 1 == 1;
        let (x, y) = (l % 8, l / 8);
        if x < 4 {
            let at = (0x400 + y * 5 + x) as usize;
            assert_eq!(w2.mem[at], if on { f(l as f32 * 1.5) } else { 0xcccc_cccc });
        }
        let at = (0x800 + y * 8 + x) as usize;
        let want = if on && l != 9 {
            l | (100 + l) << 8 | (200 - l) << 16
        } else {
            0xcccc_cccc
        };
        assert_eq!(w2.mem[at], want, "lane {l}");
    }
    for y in 0..4 {
        assert_eq!(w2.mem[0x400 + y * 5 + 4], 0xcccc_cccc);
    }
    assert_eq!(w2.fault, fault::IMAGE);
}

/// Point sampling at texel centres of a 4 x 4 RGBA8 UNORM image:
/// normalized coordinates, WRAP in X (one period on) and CLAMP_LAST_TEXEL
/// in Y (past the edge), DMASK 0b0101; SAMPLE_LZ and SAMPLE_L the same.
#[test]
fn image_sample_point() {
    let mut w = Wave::new();
    for k in 0..16u32 {
        w.mem[(0x400 + k) as usize] = 0x8040_20ff ^ k.wrapping_mul(0x0f1e_2d3c);
    }
    w.s[8..16].copy_from_slice(&tsharp(0x1000, 56, [4, 4, 4], IDENTITY, 9));
    w.s[16..20].copy_from_slice(&ssharp(0, 2));
    for l in 0..32u32 {
        let lu = l as usize;
        let (x, y) = (l % 4, l / 4);
        let wrap = if l % 3 == 0 { 1.0 } else { 0.0 };
        w.v[0][lu] = f((x as f32 + 0.5) / 4.0 + wrap);
        w.v[1][lu] = f((y as f32 + 0.5) / 4.0);
        w.v[2][lu] = f(3.0);
    }
    let code = prog(&[
        mimg(32, 1, 5, false, [0, 4, 2, 4]),
        mimg(39, 1, 5, false, [0, 6, 2, 4]),
        mimg(36, 1, 5, false, [0, 8, 2, 4]),
    ]);
    assert_eq!(
        dis(&code[0..2]),
        "image_sample v[4:5], v[0:1], s[8:15], s[16:19] dmask:0x5 dim:SQ_RSRC_IMG_2D"
    );
    assert_eq!(
        dis(&code[4..6]),
        "image_sample_l v[8:9], v[0:2], s[8:15], s[16:19] dmask:0x5 dim:SQ_RSRC_IMG_2D"
    );
    let w2 = run(&code, &w);
    for l in 0..32u32 {
        let (x, y) = (l % 4, (l / 4).min(3));
        let t = w.mem[(0x400 + y * 4 + x) as usize];
        let ch = |k: u32| norm_f32(t >> (8 * k) & 0xff, 8, false);
        let want = [ch(0), ch(2)];
        for at in [4, 6, 8] {
            assert_eq!(lanes(&w2, at, 2, l as usize), want, "lane {l} v{at}");
        }
    }
    assert_eq!(w2.fault, 0);
}

/// MIRROR in X with unnormalized coordinates (the instruction's UNORM
/// bit), and resources outside the subset: a tiled T#, a bilinear S# and
/// TRUNC_COORD clear each read zero and are reported.
#[test]
fn image_sample_mirror_and_faults() {
    let mut w = Wave::new();
    for k in 0..4u32 {
        w.mem[(0x400 + k) as usize] = 0x4000_0000 | k;
    }
    w.s[8..16].copy_from_slice(&tsharp(0x1000, 20, [4, 1, 4], R_ONLY, 9));
    w.s[16..20].copy_from_slice(&ssharp(1, 0));
    let mut tiled = tsharp(0x1000, 20, [4, 1, 4], R_ONLY, 9);
    tiled[3] |= 1 << 20;
    w.s[24..32].copy_from_slice(&tiled);
    let mut bilinear = ssharp(1, 0);
    bilinear[2] = 1 << 20 | 1 << 22;
    w.s[32..36].copy_from_slice(&bilinear);
    w.s[36..40].copy_from_slice(&[1, 0, 0, 0]);
    for l in 0..32u32 {
        w.v[0][l as usize] = f(l as f32 - 8.0 + 0.5);
        w.v[1][l as usize] = f(0.5);
    }
    let code = prog(&[
        mimg(32, 1, 1, true, [0, 4, 2, 4]),
        mimg(32, 1, 1, true, [0, 5, 6, 4]),
        mimg(32, 1, 1, true, [0, 6, 2, 8]),
        mimg(32, 1, 1, true, [0, 7, 2, 9]),
    ]);
    let w2 = run(&code, &w);
    for l in 0..32i32 {
        let m = (l - 8).rem_euclid(8);
        let x = if m >= 4 { 7 - m } else { m };
        assert_eq!(w2.v[4][l as usize], 0x4000_0000 | x as u32, "lane {l}");
        assert_eq!(lanes(&w2, 5, 3, l as usize), [0, 0, 0]);
    }
    assert_eq!(w2.fault, fault::IMAGE);
}

/// What the image lowering refuses by the instruction alone.
#[test]
fn image_refusals() {
    let base = mimg(0, 1, 1, true, [0, 4, 2, 0]);
    let d16 = vec![base[0], base[1] | 1 << 31];
    let a16 = vec![base[0], base[1] | 1 << 30];
    let tfe = vec![base[0] | 1 << 16, base[1]];
    let r128 = vec![base[0] | 1 << 15, base[1]];
    let cube = mimg(0, 3, 1, true, [0, 4, 2, 0]);
    for (code, name, why) in [
        (d16, "IMAGE_LOAD", "D16"),
        (a16, "IMAGE_LOAD", "A16"),
        (tfe, "IMAGE_LOAD", "TFE"),
        (r128, "IMAGE_LOAD", "R128"),
        (cube, "IMAGE_LOAD", "DIM"),
        (mimg(1, 1, 1, true, [0, 4, 2, 0]), "IMAGE_LOAD_MIP", ""),
        (mimg(40, 1, 1, false, [0, 4, 2, 4]), "IMAGE_SAMPLE_C", ""),
        (mimg(14, 1, 1, true, [0, 4, 2, 0]), "IMAGE_GET_RESINFO", ""),
    ] {
        match lower_with(&prog(&[code]), &options()) {
            Err(LowerError::Unsupported(m)) => {
                assert!(m.starts_with(name) && m.contains(why), "{m}")
            }
            Ok(_) => panic!("{name} {why} lowered"),
        }
    }
}
