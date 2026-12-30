use crate::common::*;
use relift_gpu_amdgpu::lower::{ABI_FAULT, ABI_WORDS, Lower, Options, Stage, vertex_lane_local};
use relift_gpu_amdgpu::{Decode, Isa};
use relift_gpu_spvi::Module;

pub(super) const TRUE: [u32; 7] = [31, 63, 151, 183, 215, 247, 255];

fn forms(op: u32) -> [Vec<u32>; 2] {
    [vopc(op, v(2), 7), vop3(op, 10, [v(2), v(7), 0])]
}

#[test]
fn cmpx_true_preserves_the_whole_wave() {
    for op in TRUE {
        let mut cases = Vec::from(forms(op));
        cases.push([vopc(op, LIT, 7), vec![0x7fc0_7e00]].concat());
        cases.push([vop3(op, 10, [LIT, v(7), 0]), vec![0x7fc0_7e00]].concat());
        if matches!(op, 31 | 151 | 215 | 255) {
            cases.push([vopc(op, 249, 7), vec![0x0606_0001]].concat());
        }
        for cmp in cases {
            let p = Isa::Ps5.decode_all(&prog(&[cmp])).unwrap();
            assert!(p[0].name().starts_with("V_CMPX_T"));
            let binary = Isa::Ps5.lower(&p, &options()).unwrap();
            let module = Module::parse(&binary);
            for exec in [0, 1, 0x8001_0042, u32::MAX] {
                let mut wave = Wave::new();
                wave.s[EXEC_LO as usize] = exec;
                wave.s[EXEC_HI as usize] = 0x8765_4321;
                wave.s[VCC_LO as usize] = 0x5555_aaaa;
                wave.s[10] = 0xdead_beef;
                wave.scc = true;
                wave.splat(2, 0x7fc0_7e00);
                wave.splat(3, 0x7ff8_0000);
                assert_eq!(run_module(&module, &wave), wave);
            }
        }
    }
}

#[test]
fn cmpx_true_keeps_the_sparse_high_half_and_tail() {
    let mut o = Options::compute_wave(2, [59, 1, 1], 0, 0);
    o.wave64 = true;
    let inv = Invocation {
        abi: [0; ABI_WORDS as usize],
        mem: vec![u32::MAX; 64],
        inputs: vec![],
        outputs: vec![],
    };
    for op in TRUE {
        for cmp in forms(op) {
            let code = prog(&[
                vop2(26, 1, int(2), 0),
                [sop2(14, EXEC_LO, EXEC_LO, LIT), vec![0x8000_0042]].concat(),
                [sop2(14, EXEC_HI, EXEC_HI, LIT), vec![0xfc01_0001]].concat(),
                cmp,
                global(28, 0, 1, 0, 0, 0),
                sopp(12, 0),
            ]);
            let p = Isa::Ps5.decode_all(&code).unwrap();
            let shader = Isa::Ps5.lower(&p, &o).unwrap();
            spirv_val(&shader);
            let result = execute_module(&shader, &o, &inv, [0; 3], 0);
            assert_eq!(result.abi[ABI_FAULT as usize], 0);
            for (lane, &value) in result.mem.iter().enumerate() {
                let active = matches!(lane, 1 | 6 | 31 | 32 | 48 | 58);
                assert_eq!(value, if active { lane as u32 } else { u32::MAX });
            }
        }
    }
}

#[test]
fn cmpx_true_preserves_but_does_not_create_uniform_exec() {
    for wide in [false, true] {
        let mov = if wide { 4 } else { 3 };
        for op in TRUE {
            for cmp in forms(op) {
                let capture = |before, cmp| {
                    let code = prog(&[
                        sop1(mov, 8, EXEC_LO),
                        before,
                        cmp,
                        sop1(mov, 10, EXEC_LO),
                        sop1(mov, EXEC_LO, 8),
                        vop1(1, 4, 10),
                        exp(12, 15, true, false, [4; 4]),
                    ]);
                    let p = Isa::Ps5.decode_all(&code).unwrap();
                    vertex_lane_local(&p, wide)
                };
                assert!(!capture(vop1(1, 2, 128), cmp.clone()));
                let ordinary = prog(&[
                    vopc(op - 16, v(2), 7),
                    vop1(1, 4, VCC_LO),
                    exp(12, 15, true, false, [4; 4]),
                ]);
                let p = Isa::Ps5.decode_all(&ordinary).unwrap();
                assert!(!vertex_lane_local(&p, wide));
                assert!(!capture(vopc(17, v(2), 7), cmp.clone()));
                assert!(capture(vopc(16, v(2), 7), cmp), "lost zero EXEC: {op}");
            }
        }
    }
}

#[test]
fn cmpx_true_graphics_exports() {
    for stage in [Stage::Vertex, Stage::Pixel] {
        let vs = stage == Stage::Vertex;
        let inv = Invocation {
            abi: [0; ABI_WORDS as usize],
            mem: vec![0; 4],
            inputs: if vs {
                vec![(builtin(1, 42), vec![8]), (builtin(1, 43), vec![0])]
            } else {
                vec![]
            },
            outputs: vec![(if vs { builtin(3, 0) } else { out_loc(0) }, 4)],
        };
        for wide in [false, true] {
            let mut o = Options::graphics(stage, 0, 0);
            o.wave64 = wide;
            let mov = if wide { 4 } else { 3 };
            for op in TRUE {
                for (form, cmp) in forms(op).into_iter().enumerate() {
                    let code = prog(&[
                        sop1(mov, 8, EXEC_LO),
                        vop1(1, 6, 128),
                        cmp.clone(),
                        vop1(1, 6, 242),
                        vopc(16, v(2), 7),
                        cmp,
                        vop1(1, 6, 128),
                        sop1(mov, 10, EXEC_LO),
                        sop1(mov, EXEC_LO, 8),
                        vop1(1, 4, 10),
                        vop1(1, 5, if wide { 11 } else { 10 }),
                        exp(if vs { 12 } else { 0 }, 15, true, !vs, [6, 4, 5, 6]),
                    ]);
                    let p = Isa::Ps5.decode_all(&code).unwrap();
                    let shader = Isa::Ps5.lower(&p, &o).unwrap();
                    spirv_val(&shader);
                    let out = execute_module(&shader, &o, &inv, [0; 3], 0);
                    let one = 1f32.to_bits();
                    assert_eq!(out.outputs[0], [one, 0, 0, one]);
                    if !vs && let Some(dir) = std::env::var_os("RELIFT_CMPX_FIXTURE") {
                        let name = format!("cmpx-{op}-{form}-{wide}.spv");
                        let bytes = shader
                            .into_iter()
                            .flat_map(u32::to_le_bytes)
                            .collect::<Vec<_>>();
                        let file = std::path::PathBuf::from(dir).join(name);
                        relift_cache::write_if_changed(&file, &bytes).unwrap();
                    }
                }
            }
        }
    }
}
