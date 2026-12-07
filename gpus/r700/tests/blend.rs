//! Latte's blend registers as host blend state (src/blend.rs): every factor
//! and combine function of AMD's R6xx/R7xx register guide (CB_BLEND_CONTROL,
//! pp. 151-154) against the Vulkan value the guide's formula names, the
//! separate-alpha rule, the per-target selection and the named errors.

use relift_gpu_r700::blend::{self, Blend, Factor, Op, Stage};

/// CB_COLOR_CONTROL as GX2 leaves it (ROP3 copy) with blending on target 0.
const ON: u32 = 0x00cc_0000 | 1 << 8;
/// GX2InitColorBufferRegs for a 1280x720 RGBA8 UNORM buffer.
const INFO: u32 = 0x0810_0468;

fn ctl(csrc: u32, ccomb: u32, cdst: u32, asrc: u32, acomb: u32, adst: u32, sep: bool) -> u32 {
    csrc | ccomb << 5 | cdst << 8 | asrc << 16 | acomb << 21 | adst << 24 | u32::from(sep) << 29
}

fn one(v: u32) -> Blend {
    blend::of(ON, INFO, v, 0).expect("defined").expect("blends")
}

/// The guide's factor values and the Vulkan factor each one is.
const FACTORS: [(u32, Factor); 15] = [
    (0, Factor::Zero),
    (1, Factor::One),
    (2, Factor::SrcColor),
    (3, Factor::OneMinusSrcColor),
    (4, Factor::SrcAlpha),
    (5, Factor::OneMinusSrcAlpha),
    (6, Factor::DstAlpha),
    (7, Factor::OneMinusDstAlpha),
    (8, Factor::DstColor),
    (9, Factor::OneMinusDstColor),
    (10, Factor::SrcAlphaSaturate),
    (13, Factor::ConstantColor),
    (14, Factor::OneMinusConstantColor),
    (19, Factor::ConstantAlpha),
    (20, Factor::OneMinusConstantAlpha),
];

/// The guide's combine functions and the Vulkan operation of each.
const OPS: [(u32, Op); 5] = [
    (0, Op::Add),
    (1, Op::Subtract),
    (2, Op::Min),
    (3, Op::Max),
    (4, Op::ReverseSubtract),
];

#[test]
fn every_defined_factor_maps_in_source_and_destination_of_colour_and_alpha() {
    for (v, f) in FACTORS {
        // Colour source, destination.
        let b = one(ctl(v, 0, 1, 0, 0, 0, false));
        assert_eq!((b.color.src, b.color.dst), (f, Factor::One), "src {v}");
        let b = one(ctl(0, 0, v, 0, 0, 0, false));
        assert_eq!((b.color.src, b.color.dst), (Factor::Zero, f), "dst {v}");
        // Separate alpha uses its own fields, the colour ones stay.
        let b = one(ctl(1, 0, 0, v, 0, 1, true));
        assert_eq!((b.color.src, b.color.dst), (Factor::One, Factor::Zero));
        assert_eq!(
            (b.alpha.src, b.alpha.dst),
            (f, Factor::One),
            "alpha src {v}"
        );
        let b = one(ctl(1, 0, 0, 1, 0, v, true));
        assert_eq!(
            (b.alpha.src, b.alpha.dst),
            (Factor::One, f),
            "alpha dst {v}"
        );
    }
}

#[test]
fn the_vulkan_numbers_are_the_enum_values() {
    // VkBlendFactor / VkBlendOp, which rlr7_blend hands to the runtime.
    assert_eq!(Factor::Zero as u32, 0);
    assert_eq!(Factor::SrcAlpha as u32, 6);
    assert_eq!(Factor::OneMinusSrcAlpha as u32, 7);
    assert_eq!(Factor::ConstantColor as u32, 10);
    assert_eq!(Factor::OneMinusConstantAlpha as u32, 13);
    assert_eq!(Factor::SrcAlphaSaturate as u32, 14);
    assert_eq!(Op::Add as u32, 0);
    assert_eq!(Op::Subtract as u32, 1);
    assert_eq!(Op::ReverseSubtract as u32, 2);
    assert_eq!(Op::Min as u32, 3);
    assert_eq!(Op::Max as u32, 4);
}

#[test]
fn every_combine_function_maps_for_colour_and_alpha() {
    for (v, o) in OPS {
        let b = one(ctl(1, v, 1, 1, 0, 1, false));
        assert_eq!((b.color.op, b.alpha.op), (o, o), "shared {v}");
        let b = one(ctl(1, 0, 1, 1, v, 1, true));
        assert_eq!((b.color.op, b.alpha.op), (Op::Add, o), "alpha {v}");
    }
}

#[test]
fn src_alpha_over_is_the_usual_blend() {
    // GX2SetBlendControl(RT0, SRC_ALPHA, INV_SRC_ALPHA, ADD, no separate alpha).
    let b = one(ctl(4, 0, 5, 0, 0, 0, false));
    let s = Stage {
        src: Factor::SrcAlpha,
        dst: Factor::OneMinusSrcAlpha,
        op: Op::Add,
    };
    assert_eq!(b, Blend { color: s, alpha: s });
}

#[test]
fn without_separate_alpha_the_alpha_fields_are_ignored() {
    let b = one(ctl(4, 0, 5, 1, 3, 1, false));
    assert_eq!(b.alpha, b.color);
}

#[test]
fn the_dx9_both_modes_set_both_factors() {
    let b = one(ctl(11, 0, 0, 0, 0, 0, false));
    assert_eq!(
        (b.color.src, b.color.dst),
        (Factor::SrcAlpha, Factor::OneMinusSrcAlpha)
    );
    let b = one(ctl(12, 0, 0, 0, 0, 0, false));
    assert_eq!(
        (b.color.src, b.color.dst),
        (Factor::OneMinusSrcAlpha, Factor::SrcAlpha)
    );
    let b = one(ctl(0, 0, 0, 11, 0, 0, true));
    assert_eq!(
        (b.alpha.src, b.alpha.dst),
        (Factor::SrcAlpha, Factor::OneMinusSrcAlpha)
    );
}

#[test]
fn no_blending_is_none() {
    // Enable bit clear.
    assert_eq!(
        blend::of(0x00cc_0000, INFO, ctl(4, 0, 5, 0, 0, 0, false), 0),
        Ok(None)
    );
    // Another target's bit.
    assert_eq!(blend::of(0x00cc_0000 | 1 << 9, INFO, 0, 0), Ok(None));
    // BLEND_BYPASS: "blending (but not fog) is disabled".
    assert_eq!(
        blend::of(ON, INFO | 1 << 22, ctl(4, 0, 5, 0, 0, 0, false), 0),
        Ok(None)
    );
    assert!(!blend::enabled(ON, INFO | 1 << 22, 0));
    assert!(blend::enabled(ON, INFO, 0));
    assert!(blend::enabled(0x00cc_0000 | 1 << 11, INFO, 3));
}

#[test]
fn per_mrt_blend_selects_the_register() {
    assert!(!blend::per_target(ON));
    assert!(blend::per_target(ON | 0x80));
}

#[test]
fn what_the_host_cannot_say_is_a_named_error() {
    let err = |control: u32, info: u32, v: u32| blend::of(control, info, v, 0).unwrap_err();
    // Dual-source factors, in each field.
    for f in 15..=18 {
        assert!(err(ON, INFO, ctl(f, 0, 0, 0, 0, 0, false)).contains("COLOR_SRCBLEND"));
        assert!(err(ON, INFO, ctl(0, 0, f, 0, 0, 0, false)).contains("COLOR_DESTBLEND"));
        assert!(err(ON, INFO, ctl(0, 0, 0, f, 0, 0, true)).contains("ALPHA_SRCBLEND"));
        assert!(err(ON, INFO, ctl(0, 0, 0, 0, 0, f, true)).contains("ALPHA_DESTBLEND"));
    }
    // Values past the guide's last (20) and combine functions 5..7.
    for f in 21..32 {
        assert!(err(ON, INFO, ctl(f, 0, 0, 0, 0, 0, false)).contains("not a blend factor"));
    }
    for c in 5..8 {
        assert!(err(ON, INFO, ctl(0, c, 0, 0, 0, 0, false)).contains("COLOR_COMB_FCN"));
        assert!(err(ON, INFO, ctl(0, 0, 0, 0, c, 0, true)).contains("ALPHA_COMB_FCN"));
    }
    // The dx9 modes are source-field modes.
    assert!(err(ON, INFO, ctl(0, 0, 11, 0, 0, 0, false)).contains("destination field"));
    // The alpha fields are not read without SEPARATE_ALPHA_BLEND.
    assert!(blend::of(ON, INFO, ctl(0, 0, 0, 17, 7, 31, false), 0).is_ok());
    // OPACITY_WEIGHT, fog, degamma, dither, integer and float targets.
    assert!(err(ON, INFO, 1 << 13).contains("OPACITY_WEIGHT"));
    assert!(err(ON | 1, INFO, 0).contains("FOG_ENABLE"));
    assert!(err(ON | 8, INFO, 0).contains("DEGAMMA_ENABLE"));
    assert!(err(ON | 4, INFO, 0).contains("DITHER_ENABLE"));
    assert!(
        blend::of(ON | 4, INFO | 1 << 25, 0, 0).is_ok(),
        "ROUND_TRUNCATE does not dither"
    );
    assert!(err(ON, INFO & !(7 << 12) | 4 << 12, 0).contains("NUMBER_TYPE"));
    assert!(err(ON, INFO & !(7 << 12) | 7 << 12, 0).contains("NUMBER_TYPE"));
    // SNORM blends on the host.
    assert!(blend::of(ON, INFO & !(7 << 12) | 1 << 12, 0, 0).is_ok());
}
