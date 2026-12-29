use super::common::{global, int, prog, sop2, sopp, spirv_val, v, vop1, vop2};
use relift_gpu_amdgpu::lower::{Options, lower_ps5_live_v2};
use relift_gpu_amdgpu::{Decode, Isa};

fn options() -> Options {
    let mut o = Options::compute_wave(2, [64, 1, 1], 3, 0);
    o.wave64 = true;
    o.float_mode = 0xc0;
    o.ieee = false;
    o
}

fn kernel(op: Vec<u32>) -> Vec<u32> {
    prog(&[
        sop2(30, 4, 3, int(6)),
        sop2(16, 4, 4, 2),
        sop2(30, 4, 4, int(6)),
        vop2(28, 1, 4, 0),
        vop2(26, 1, int(2), 1),
        global(12, 2, 1, 0, 0, 0),
        sopp(12, 0),
        op,
        global(28, 0, 1, 4, 0, 0),
    ])
}

#[test]
fn ps5_plain_cosine_lowers() {
    let p = Isa::Ps5.decode_all(&kernel(vop1(54, 4, v(2)))).unwrap();
    let spv = lower_ps5_live_v2(&p, &options()).unwrap();
    spirv_val(&spv);
}

#[test]
fn ps5_cosine_near_misses_stay_named() {
    let o = options();
    let valid = vop1(54, 4, v(2));
    let refuses = |inst, options: &Options, name: &str| {
        let p = Isa::Ps5.decode_all(&kernel(inst)).unwrap();
        let result = lower_ps5_live_v2(&p, options);
        assert!(
            matches!(&result, Err(e) if e.to_string().contains(name)),
            "{result:?}"
        );
    };
    for bits in [0, 0x40, 0x80, 0xc1, 0xf0] {
        refuses(
            valid.clone(),
            &Options {
                float_mode: bits,
                ..o
            },
            "V_COS_F32",
        );
    }
    refuses(valid.clone(), &Options { ieee: true, ..o }, "V_COS_F32");
    refuses(
        valid,
        &Options {
            wave64: false,
            ..Options::compute_wave(2, [32, 1, 1], 3, 0)
        },
        "V_COS_F32",
    );
    refuses(vop1(54, 4, 0), &o, "V_COS_F32");
    refuses(vec![vop1(54, 4, 249)[0], 0x00060602], &o, "V_COS_F32");
    refuses(vop1(53, 4, v(2)), &o, "V_SIN_F32");
}
