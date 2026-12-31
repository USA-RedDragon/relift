use super::common::*;
use relift_gpu_amdgpu::lower::{ABI_FAULT, Lower, Options, Stage, lower_ps5_fast_wave64};
use relift_gpu_amdgpu::{Decode, Isa};

fn triangle(waves: u32, local: bool) -> Vec<u32> {
    let mut code: Vec<_> = [
        sop1(4, EXEC_LO, int(-1)),
        vec![sop2(39, VCC_LO, 3, LIT)[0], 0x40018],
        sopp(5, 5),
        sop1(4, EXEC_LO, int(1)),
        vop1(1, 8, int(0)),
        vec![0xd834001c, 0x508],
        sop1(4, EXEC_LO, int(-1)),
        sopp(12, 0),
        sopp(10, 0),
        vop1(1, 10, int(0)),
        vec![0xd8d8001c, 0x1700000a],
        sopp(12, 0),
    ]
    .into_iter()
    .flatten()
    .collect();
    let body = prog(&[
        sop1(4, EXEC_LO, int(if waves == 2 { 1 } else { 4 })),
        vop1(2, 12, v(if local { 5 } else { 23 })),
        sop1(4, EXEC_LO, int(-1)),
        vop3(869, 2, [int(-1), int(3), 0]),
        vopc(212, int(6), 2),
        vop1(1, 11, 12),
        vop2(26, 3, int(31), 2),
        vop2(27, 4, int(2), 2),
        vop2(26, 4, int(30), 4),
        vec![vop2(28, 3, LIT, 3)[0], 1f32.to_bits()],
        vec![vop2(28, 4, LIT, 4)[0], 1f32.to_bits()],
        vop1(1, 7, int(0)),
        vop1(1, 9, 242),
        vec![sop2(0, M0, LIT, int(3))[0], 4096],
        sopp(16, 9),
        sop1(4, EXEC_LO, int(1)),
        vec![vop1(1, 6, LIT)[0], 0x00200400],
        exp(20, 1, true, false, [6, 0, 0, 0]),
        sop1(4, EXEC_LO, int(7)),
        exp(12, 15, true, false, [3, 4, 7, 9]),
        exp(32, 15, false, false, [11, 7, 7, 9]),
        exp(33, 15, false, false, [7; 4]),
    ]);
    if waves == 2 {
        code.extend(sopp(4, (body.len() - 1) as i16));
    }
    code.extend(body);
    code
}

#[test]
fn fast_wave64_broadcast() {
    let mut out = Vec::new();
    for (name, waves, local) in [
        ("fast_single", 1, false),
        ("ngg_repack", 2, false),
        ("fast_local", 2, true),
    ] {
        check_wave(name, waves, local, &mut out);
    }
    if let Some(path) = std::env::var_os("RELIFT_FAST_FIXTURE") {
        relift_cache::write_if_changed(std::path::Path::new(&path), &out).unwrap();
    }
}

fn check_wave(name: &str, waves: u32, local: bool, out: &mut Vec<u8>) {
    use relift_gpu_spvi::{Memory, group::run_workgroup};
    let code = triangle(waves, local);
    let mut options = Options::compute_wave(0, [64 * waves, 1, 1], 0, 0);
    options.stage = Stage::Geometry;
    options.wave64 = true;
    options.workgroup.as_mut().unwrap().lds_blocks = 1;
    let decoded = Isa::Ps5.decode_all(&code).unwrap();
    assert!(Isa::Ps5.lower(&decoded, &options).is_err());
    let spv = lower_ps5_fast_wave64(&code, waves).expect("FAST Wave64 emission");
    spirv_val(&spv);
    let mut env = env();
    env.uniforms.insert((0, 0), 0x10000);
    env.uniforms.insert((0, 1), 0x20000);
    env.uniforms.insert((0, 2), 0x30000);
    for payload in [1f32.to_bits(), 0, 0x76543210] {
        let mut abi = vec![0; 512];
        abi[..4].copy_from_slice(&payload.to_le_bytes());
        abi[4..8].copy_from_slice(&(!payload).to_le_bytes());
        let mem = Memory {
            regions: vec![
                (0x10000, abi),
                (0x20000, vec![0; 512]),
                (0x30000, vec![255; 2048]),
            ],
        };
        let mut done = run_workgroup(
            &spv,
            &env,
            &Memory { regions: vec![] },
            mem,
            [waves, 1, 1],
            1,
            1000000,
        )
        .unwrap();
        assert_eq!(done.mem.read(0x10000 + 4 * u64::from(ABI_FAULT), 4), 0);
        let mut word = |n: u64| done.mem.read(0x30000 + 4 * n, 4) as u32;
        for (i, [x, y]) in [[-1f32, -1f32], [1., 1.], [-1., 1.]]
            .into_iter()
            .enumerate()
        {
            let base = 12 * i as u64;
            assert_eq!(
                word(base + 4),
                if local { !payload } else { payload },
                "FAST broadcast bits"
            );
            assert_eq!(word(base), x.to_bits());
            assert_eq!(word(base + 1), y.to_bits());
        }
        assert_eq!(word(36), u32::MAX);
        assert_eq!(
            (384..388).map(&mut word).collect::<Vec<_>>(),
            [0, 1, 2, u32::MAX]
        );
        assert_eq!(
            (416..422).map(word).collect::<Vec<_>>(),
            [3, 1, 0, 0, 0, u32::MAX]
        );
    }
    use std::io::Write;
    let reader = relift_gpu_amdgpu::lower::vertex_reader();
    spirv_val(&reader);
    writeln!(out, "static const uint32_t {name}[] = {{").unwrap();
    for word in [vec![spv.len() as u32], spv, reader].concat() {
        writeln!(out, "0x{word:08x},").unwrap();
    }
    writeln!(out, "}};").unwrap();
}

#[test]
fn fast_wave64_refusals() {
    for (program, waves) in [(1, 0), (1, 2), (2, 1), (2, 3)] {
        assert!(lower_ps5_fast_wave64(&triangle(program, false), waves).is_err());
    }
    let mut bad = triangle(2, false);
    let branch = bad.iter_mut().find(|w| **w >> 16 == 0xbf84).unwrap();
    *branch -= 1;
    assert!(lower_ps5_fast_wave64(&bad, 2).is_err());
    for (old, new) in [
        (0xbf850005, 0xbf840005),
        (0x508, 0x608),
        (0xd8d8001c, 0xd8d80020),
        (0xbf8a0000, 0xbf800000),
        (0xbefe0484, 0xbefe0480),
        (vopc(212, int(6), 2)[0], vopc(212, int(7), 2)[0]),
        (4096, 8192),
        (0x00200400, 0x00300400),
        (0xbefe0487, 0xbefe048f),
    ] {
        let mut words = triangle(1, false);
        *words.iter_mut().find(|w| **w == old).unwrap() = new;
        assert!(lower_ps5_fast_wave64(&words, 1).is_err(), "{old:x}");
    }
}
