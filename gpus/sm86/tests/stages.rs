mod common;

use relift_gpu_nv::program::{Program, Stage};
use relift_gpu_nv::translate::{
    GsInput, Options, Pipeline, TESS_LEVEL_SPEC, TessDomain, TessOutput, TessSpacing,
    XfbGlslcBuffer, XfbLayout, translate, translate_with,
};

const RZ: u64 = 255;

/// One instruction from its 12-bit opcode and form, with no guard and
/// default scheduling.
fn w(op: u32, fields: &[(u32, u32, u64)]) -> [u8; 16] {
    let mut x: u128 = u128::from(op) | (7u128 << 12) | (7u128 << 110) | (7u128 << 113);
    for &(lo, len, v) in fields {
        let m = ((1u128 << len) - 1) << lo;
        x = (x & !m) | ((u128::from(v) << lo) & m);
    }
    x.to_le_bytes()
}

fn s2r(d: u64, sr: u64) -> [u8; 16] {
    w(0x919, &[(16, 8, d), (72, 8, sr)])
}

const SR_LANEID: u64 = 0;
const SR_INVOCATION_ID: u64 = 17;
const SR_INVOCATION_INFO: u64 = 29;

fn prmt_imm(d: u64, a: u64, imm: u64) -> [u8; 16] {
    w(0x816, &[(16, 8, d), (24, 8, a), (32, 32, imm), (64, 8, RZ)])
}

fn imad_imm(d: u64, a: u64, b: u64, imm: u64) -> [u8; 16] {
    w(
        0x424,
        &[
            (16, 8, d),
            (24, 8, a),
            (64, 8, b),
            (32, 32, imm),
            (72, 8, 2),
            (80, 8, 0x8e),
            (88, 3, 7),
        ],
    )
}

fn imad(d: u64, a: u64, b: u64, c: u64) -> [u8; 16] {
    w(
        0x224,
        &[
            (16, 8, d),
            (24, 8, a),
            (32, 8, b),
            (64, 8, c),
            (72, 8, 2),
            (80, 8, 0x8e),
            (88, 3, 7),
        ],
    )
}

fn iadd3(d: u64, a: u64, b: u64, negb: bool) -> [u8; 16] {
    w(
        0x210,
        &[
            (16, 8, d),
            (24, 8, a),
            (32, 8, b),
            (63, 1, u64::from(negb)),
            (64, 8, RZ),
            (72, 8, 0xe0),
            (80, 8, 0xff),
            (88, 3, 7),
        ],
    )
}

fn isberd(d: u64, a: u64, imm: u64, mods: u64) -> [u8; 16] {
    w(
        0x923,
        &[(16, 8, d), (24, 8, a), (40, 16, imm), (74, 6, mods)],
    )
}

fn isbewr(a: u64, s: u64) -> [u8; 16] {
    w(0x927, &[(24, 8, a), (32, 8, s), (79, 1, 1)])
}

fn mov_imm(d: u64, v: u64) -> [u8; 16] {
    w(0x802, &[(16, 8, d), (32, 32, v), (72, 4, 0xf)])
}

fn size(n: u64) -> u64 {
    n - 1
}

fn ald(d: u64, off: u64, vtx: u64, n: u64, o: bool, p: bool) -> [u8; 16] {
    w(
        0x321,
        &[
            (16, 8, d),
            (24, 8, RZ),
            (32, 8, vtx),
            (40, 11, off),
            (74, 2, size(n)),
            (76, 1, u64::from(p)),
            (79, 1, u64::from(o)),
        ],
    )
}

fn ast(off: u64, s: u64, vtx: u64, n: u64, p: bool) -> [u8; 16] {
    w(
        0x322,
        &[
            (24, 8, RZ),
            (32, 8, s),
            (40, 11, off),
            (64, 8, vtx),
            (74, 2, size(n)),
            (76, 1, u64::from(p)),
        ],
    )
}

fn fmul(d: u64, a: u64, b: u64) -> [u8; 16] {
    w(0x220, &[(16, 8, d), (24, 8, a), (32, 8, b), (84, 3, 4)])
}

fn ffma(d: u64, a: u64, b: u64, c: u64) -> [u8; 16] {
    w(0x223, &[(16, 8, d), (24, 8, a), (32, 8, b), (64, 8, c)])
}

fn fadd(d: u64, a: u64, b: u64) -> [u8; 16] {
    w(0x221, &[(16, 8, d), (24, 8, a), (32, 8, b)])
}

fn out(kind: u64, d: u64, a: u64) -> [u8; 16] {
    w(0x324, &[(16, 8, d), (24, 8, a), (32, 8, RZ), (78, 2, kind)])
}

const OUT_FINAL: u64 = 0;
const OUT_EMIT: u64 = 1;
const OUT_CUT: u64 = 2;

fn bar_sync() -> [u8; 16] {
    w(0xb1d, &[])
}

fn exit() -> [u8; 16] {
    w(0x94d, &[(87, 3, 7)])
}

fn halt() -> [u8; 16] {
    w(0x947, &[(34, 48, 0xffff_ffff_fffc), (87, 3, 7)])
}

fn sph(stage: u32, extra: &[(usize, u32)]) -> Vec<u8> {
    let mut s = [0u32; 32];
    s[0] = 1 | (4 << 5) | (stage << 10);
    for &(i, v) in extra {
        s[i] |= v;
    }
    s.iter().flat_map(|x| x.to_le_bytes()).collect()
}

fn program(stage: u32, extra: &[(usize, u32)], code: &[[u8; 16]]) -> Program {
    let mut b = sph(stage, extra);
    for c in code {
        b.extend(c);
    }
    b.extend(exit());
    b.extend(halt());
    relift_gpu_sm86::program::parse(&b)
}

fn dump(name: &str, words: &[u32]) {
    if let Some(dir) = std::env::var_os("RELIFT_SM86_DUMP") {
        let bytes: Vec<u8> = words.iter().flat_map(|w| w.to_le_bytes()).collect();
        let path = std::path::Path::new(&dir).join(format!("{name}.spv"));
        relift_cache::write_if_changed(&path, &bytes).unwrap_or_else(|e| panic!("{name}: {e}"));
    }
}

/// The instructions of a module: (opcode, operands).
fn insts(words: &[u32]) -> Vec<(u32, Vec<u32>)> {
    let mut v = Vec::new();
    let mut k = 5;
    while k < words.len() {
        let n = (words[k] >> 16) as usize;
        v.push((words[k] & 0xffff, words[k + 1..k + n.max(1)].to_vec()));
        k += n.max(1);
    }
    v
}

fn count(words: &[u32], opcode: u32) -> usize {
    insts(words).iter().filter(|(o, _)| *o == opcode).count()
}

fn model(words: &[u32]) -> u32 {
    insts(words)
        .iter()
        .find(|(o, _)| *o == 15)
        .expect("entry point")
        .1[0]
}

/// The stage's execution modes, without the float controls (SignedZeroInfNanPreserve).
fn modes(words: &[u32]) -> Vec<Vec<u32>> {
    insts(words)
        .into_iter()
        .filter(|(o, a)| *o == 16 && a.get(1) != Some(&4461))
        .map(|(_, a)| a[1..].to_vec())
        .collect()
}

fn builtin(words: &[u32], b: u32) -> bool {
    insts(words)
        .iter()
        .any(|(o, a)| *o == 71 && a.get(1) == Some(&11) && a.get(2) == Some(&b))
}

fn decorated(words: &[u32], d: u32) -> usize {
    insts(words)
        .iter()
        .filter(|(o, a)| *o == 71 && a.get(1) == Some(&d))
        .count()
}

fn spec_ids(words: &[u32]) -> Vec<u32> {
    insts(words)
        .iter()
        .filter(|(o, a)| *o == 71 && a.get(1) == Some(&1))
        .map(|(_, a)| a[2])
        .collect()
}

/// The handle of input vertex `k` the way the hardware's programs build
/// it: `ISBERD [byte2 * byte0 + k]` of SR_INVOCATION_INFO.
fn handles(info: u64, dsts: &[u64]) -> Vec<[u8; 16]> {
    let mut v = vec![
        s2r(info, SR_INVOCATION_INFO),
        prmt_imm(2, info, 0x7772),
        prmt_imm(3, info, 0x7770),
    ];
    for (k, &d) in dsts.iter().enumerate() {
        v.push(imad_imm(d, 2, 3, k as u64));
        v.push(isberd(d, d, 0, 0));
    }
    v
}

#[test]
fn tess_eval_reads_patch_vertices_through_handles() {
    let mut code = vec![s2r(4, SR_LANEID), ald(4, 0x2f0, 4, 2, true, false)];
    code.extend(handles(0, &[6, 7, 8]));
    code.push(mov_imm(9, 0x8000_0000));
    for base in [0x70, 0x80] {
        for (k, h) in [6, 7, 8, 9].into_iter().enumerate() {
            code.push(ald(12 + 4 * k as u64, base, h, 4, false, false));
        }
        for c in 0..4 {
            code.push(fmul(28 + c, 12 + c, 4));
            code.push(ffma(28 + c, 16 + c, 5, 28 + c));
            code.push(ffma(28 + c, 20 + c, 5, 28 + c));
            code.push(fadd(28 + c, 28 + c, 24 + c));
        }
        code.push(ast(base, 28, RZ, 4, false));
    }
    code.extend([
        ald(12, 0x70, RZ, 1, false, true),
        ald(13, 0x0, RZ, 1, false, true),
        ald(14, 0x10, RZ, 1, false, true),
        ald(15, 0x60, RZ, 1, false, false),
        ast(0x90, 12, RZ, 4, false),
    ]);
    let p = program(3, &[], &code);
    assert_eq!(p.stage(), Stage::TessEval);
    let s = translate(&p).unwrap_or_else(|e| panic!("{e}"));
    dump("tess_eval", &s.spirv);
    assert_eq!(model(&s.spirv), 2);
    assert_eq!(modes(&s.spirv), vec![vec![22], vec![1], vec![5]]);
    for b in [0, 7, 11, 12, 13, 14] {
        assert!(builtin(&s.spirv, b), "built-in {b}");
    }
    assert!(
        !builtin(&s.spirv, 41),
        "the TessCoord lane needs no subgroup"
    );
    assert_eq!(
        s.interface.patch_inputs.iter().copied().collect::<Vec<_>>(),
        vec![5]
    );
    assert_eq!(
        s.interface.inputs.keys().copied().collect::<Vec<_>>(),
        vec![0]
    );
    assert_eq!(
        s.interface.outputs.iter().copied().collect::<Vec<_>>(),
        vec![0, 1]
    );
    assert_eq!(
        decorated(&s.spirv, 15),
        3,
        "patch input and both level arrays"
    );
    assert_eq!(s.interface.host.warp_ops, 0);
}

#[test]
fn maxwell_tessellation_patch_levels_and_coordinates() {
    const EXIT: u64 = 0xe300_0000_0007_000f;
    const MOV_IMM: u64 = 0x0100_0000_0007_f000;
    const AST: u64 = 0xeff0_0000_0007_ff00 | (RZ << 39);
    const ALD: u64 = 0xefd8_0000_0007_ff00 | (RZ << 39);
    let translate_stage = |stage: u32, code: &[u64]| {
        let mut bytes = vec![0; relift_gpu_sm53::program::SPH_LEN];
        bytes[..4].copy_from_slice(&(1 | (3 << 5) | (stage << 10)).to_le_bytes());
        bytes[11] = u8::from(stage == 2);
        for bundle in code.chunks(3) {
            bytes.extend(0u64.to_le_bytes());
            for word in bundle
                .iter()
                .copied()
                .chain(std::iter::repeat(EXIT))
                .take(3)
            {
                bytes.extend(word.to_le_bytes());
            }
        }
        let shader = relift_gpu_sm53::lower::carved_program(&bytes);
        common::translate(&shader)
            .expect("Maxwell patch stage")
            .spirv
    };
    let mut hull = vec![MOV_IMM | (0x4000_0000 << 20)];
    hull.extend(
        (0..24)
            .step_by(4)
            .map(|offset| AST | (1 << 31) | (offset << 20)),
    );
    let control = translate_stage(2, &hull);
    let evaluation = translate_stage(
        3,
        &[
            ALD | (1 << 47) | (1 << 32) | (0x2f0 << 20),
            MOV_IMM | 2,
            MOV_IMM | (0x3f80_0000 << 20) | 3,
            AST | (3 << 47) | (0x70 << 20),
        ],
    );
    assert_eq!((model(&control), model(&evaluation)), (1, 2));
    assert!(builtin(&control, 11) && builtin(&control, 12));
    assert!(builtin(&evaluation, 13) && builtin(&evaluation, 0));
}

#[test]
fn turing_quad_patch_levels_and_coordinates() {
    let mut levels = vec![mov_imm(0, 0x4000_0000)];
    levels.extend((0..24).step_by(4).map(|offset| ast(offset, 0, RZ, 1, true)));
    let hull = program(2, &[(2, 1 << 24)], &levels);
    let domain = program(
        3,
        &[],
        &[
            ald(0, 0x2f0, RZ, 2, true, false),
            mov_imm(2, 0),
            mov_imm(3, 0x3f80_0000),
            ast(0x70, 0, RZ, 4, false),
        ],
    );
    let options = Options {
        pipeline: Pipeline {
            tess_domain: TessDomain::Quads,
            patch_vertices: 4,
            ..Pipeline::default()
        },
        ..Options::default()
    };
    let control = translate_with(&hull, &options).expect("Turing patch control");
    let evaluation = translate_with(&domain, &options).expect("Turing patch evaluation");
    assert_eq!(modes(&control.spirv), vec![vec![26, 1]]);
    assert_eq!(modes(&evaluation.spirv), vec![vec![24], vec![1], vec![5]]);
    assert!(builtin(&control.spirv, 11) && builtin(&control.spirv, 12));
    assert!(builtin(&evaluation.spirv, 13) && builtin(&evaluation.spirv, 0));
}

#[test]
fn tess_eval_follows_the_pipeline_state() {
    let p = program(
        3,
        &[],
        &[
            ald(0, 0x2f0, RZ, 2, true, false),
            ast(0x70, 0, RZ, 2, false),
        ],
    );
    let o = Options {
        pipeline: Pipeline {
            tess_domain: TessDomain::Quads,
            tess_spacing: TessSpacing::FractionalOdd,
            tess_output: TessOutput::Points,
            ..Pipeline::default()
        },
        ..Options::default()
    };
    let s = translate_with(&p, &o).unwrap_or_else(|e| panic!("{e}"));
    assert_eq!(modes(&s.spirv), vec![vec![24], vec![3], vec![10], vec![5]]);
    let o = Options {
        pipeline: Pipeline {
            tess_domain: TessDomain::Isolines,
            tess_spacing: TessSpacing::FractionalEven,
            tess_output: TessOutput::TrianglesCw,
            ..Pipeline::default()
        },
        ..Options::default()
    };
    let s = translate_with(&p, &o).unwrap_or_else(|e| panic!("{e}"));
    assert_eq!(modes(&s.spirv), vec![vec![25], vec![2], vec![4]]);
}

#[test]
fn tess_control_writes_its_vertex_and_the_patch() {
    let mut code = vec![s2r(0, SR_INVOCATION_ID), s2r(5, SR_LANEID)];
    code.extend([
        s2r(1, SR_INVOCATION_INFO),
        prmt_imm(2, 1, 0x7772),
        prmt_imm(3, 1, 0x7770),
        imad(4, 2, 3, 0),
        isberd(4, 4, 0, 0),
        ald(8, 0x70, 4, 4, false, false),
        ald(12, 0x80, 4, 4, false, false),
        ast(0x70, 8, 0, 4, false),
        ast(0x80, 12, 0, 4, false),
        bar_sync(),
        iadd3(6, 5, 0, true),
        ald(16, 0x80, 6, 4, true, false),
        ast(0x70, 16, RZ, 4, true),
        mov_imm(20, 0x4000_0000),
        ast(0x0, 20, RZ, 1, true),
        ast(0x10, 20, RZ, 1, true),
        ald(21, 0x70, RZ, 1, true, true),
    ]);
    let p = program(2, &[(2, 4 << 24)], &code);
    assert_eq!(p.stage(), Stage::TessControl);
    let s = translate(&p).unwrap_or_else(|e| panic!("{e}"));
    dump("tess_control", &s.spirv);
    assert_eq!(model(&s.spirv), 1);
    assert_eq!(modes(&s.spirv), vec![vec![26, 4]]);
    assert_eq!(s.interface.output_vertices, 4);
    assert_eq!(count(&s.spirv, 224), 1, "one control barrier");
    assert!(builtin(&s.spirv, 8) && builtin(&s.spirv, 14));
    assert_eq!(
        s.interface
            .patch_outputs
            .iter()
            .copied()
            .collect::<Vec<_>>(),
        vec![5]
    );
    assert_eq!(
        s.interface.outputs.iter().copied().collect::<Vec<_>>(),
        vec![0]
    );
}

#[test]
fn tess_control_without_output_vertices_passes_the_patch_through() {
    let p = program(2, &[(1, 6 << 24)], &[]);
    let o = Options {
        pipeline: Pipeline {
            patch_vertices: 4,
            tcs_passthrough: 0b101,
            ..Pipeline::default()
        },
        ..Options::default()
    };
    let s = translate_with(&p, &o).unwrap_or_else(|e| panic!("{e}"));
    dump("tess_control_passthrough", &s.spirv);
    assert_eq!(modes(&s.spirv), vec![vec![26, 4]]);
    assert_eq!(
        s.interface.outputs.iter().copied().collect::<Vec<_>>(),
        vec![0, 2]
    );
    let mut ids = spec_ids(&s.spirv);
    ids.sort_unstable();
    assert_eq!(
        ids,
        (TESS_LEVEL_SPEC..TESS_LEVEL_SPEC + 6).collect::<Vec<_>>()
    );
    assert!(builtin(&s.spirv, 11) && builtin(&s.spirv, 12) && builtin(&s.spirv, 0));
}

fn geometry_body(code: &mut Vec<[u8; 16]>) {
    code.extend(handles(0, &[4, 5, 6]));
    code.extend([mov_imm(1, 0), ald(16, 0x60, RZ, 1, false, false)]);
    for _ in 0..2 {
        for v in [4, 5, 6] {
            code.extend([
                ald(8, 0x70, v, 4, false, false),
                ald(12, 0x80, v, 4, false, false),
                ast(0x70, 8, 1, 4, false),
                ast(0x80, 12, 1, 4, false),
                ast(0x60, 16, 1, 1, false),
                ast(0x64, RZ, 1, 1, false),
                out(OUT_EMIT, 1, 1),
            ]);
        }
        code.push(out(OUT_CUT, 1, 1));
    }
}

const GS_SPH: [(usize, u32); 4] = [(0, 1 << 28), (2, 1 << 24), (3, 7 << 24), (4, 6)];

#[test]
fn geometry_emits_and_cuts() {
    let mut code = Vec::new();
    geometry_body(&mut code);
    code.push(out(OUT_FINAL, RZ, 1));
    let p = program(4, &GS_SPH, &code);
    assert_eq!(p.stage(), Stage::Geometry);
    let s = translate(&p).unwrap_or_else(|e| panic!("{e}"));
    dump("geometry", &s.spirv);
    assert_eq!(model(&s.spirv), 3);
    assert_eq!(
        modes(&s.spirv),
        vec![vec![0, 1], vec![22], vec![26, 6], vec![29]]
    );
    assert_eq!(count(&s.spirv, 218), 6);
    assert_eq!(count(&s.spirv, 219), 2);
    assert!(builtin(&s.spirv, 7) && builtin(&s.spirv, 9));
    let o = Options {
        pipeline: Pipeline {
            gs_input: GsInput::LinesAdjacency,
            ..Pipeline::default()
        },
        ..Options::default()
    };
    let s = translate_with(&p, &o).unwrap_or_else(|e| panic!("{e}"));
    assert_eq!(modes(&s.spirv)[1], vec![21]);
}

fn lepc(d: u64) -> [u8; 16] {
    w(0x34e, &[(16, 8, d)])
}

fn atexit(code: &mut Vec<[u8; 16]>, handler: usize) {
    code.extend([
        lepc(20),
        mov_imm(22, 16 * handler as u64),
        w(
            0x210,
            &[
                (16, 8, 20),
                (24, 8, 20),
                (32, 8, 22),
                (64, 8, RZ),
                (72, 8, 0xe0),
                (80, 8, 0xf1),
                (88, 3, 7),
            ],
        ),
        w(
            0x210,
            &[
                (16, 8, 21),
                (24, 8, 21),
                (32, 8, RZ),
                (64, 8, RZ),
                (72, 8, 0xe4),
                (80, 8, 0x7f),
            ],
        ),
        w(0x357, &[(32, 8, 20)]),
    ]);
}

#[test]
fn geometry_atexit_that_only_finishes_is_dropped() {
    for (tail, ok) in [
        (out(OUT_FINAL, RZ, 1), true),
        (ast(0x70, 8, 1, 1, false), false),
    ] {
        let mut code = Vec::new();
        atexit(&mut code, 0);
        geometry_body(&mut code);
        code.push(exit());
        let at = code.len();
        code.extend([tail, w(0x957, &[])]);
        code[1] = mov_imm(22, 16 * at as u64);
        let p = program(4, &GS_SPH, &code);
        match translate(&p) {
            Ok(s) => {
                assert!(ok);
                assert_eq!(count(&s.spirv, 218), 6);
            }
            Err(e) => {
                assert!(!ok, "{e}");
                assert_eq!(e.0, "ATEXIT handler");
            }
        }
    }
}

#[test]
fn other_stage_buffer_accesses_are_refused() {
    let p = program(3, &[], &[isberd(0, RZ, 0, 0b01_1110)]);
    let e = translate(&p).err().expect("ATTR.SKEW access");
    assert!(e.0.starts_with("stage buffer ISBERD."), "{e}");
    let p = program(1, &[], &[isbewr(0, 1)]);
    assert_eq!(
        translate(&p).err().map(|e| e.0),
        Some("stage buffer ISBEWR".into())
    );
    let p = relift_gpu_sm86::program::parse(&[isberd(0, 1, 0, 0), exit(), halt()].concat());
    assert_eq!(
        translate(&p).err().map(|e| e.0),
        Some("ISBERD outside a tessellation or geometry stage".into())
    );
}

/// The id of the `vec4` constant (0, 0, 0, 1), if the module declares one.
fn zero_zero_zero_one(words: &[u32]) -> Option<u32> {
    let all = insts(words);
    let value = |id: u32| {
        all.iter()
            .find(|(o, a)| *o == 43 && a[1] == id)
            .map(|(_, a)| a[2])
    };
    all.iter().find_map(|(o, a)| {
        let parts: Vec<_> = a.get(2..)?.iter().map(|&p| value(p)).collect();
        (*o == 44 && parts == [Some(0), Some(0), Some(0), Some(0x3f80_0000)]).then_some(a[1])
    })
}

/// The id the first store into each output variable in `vars` writes.
fn first_stores(words: &[u32], vars: &[u32]) -> Vec<Option<u32>> {
    let all = insts(words);
    vars.iter()
        .map(|&v| {
            all.iter()
                .find(|(o, a)| *o == 62 && a[0] == v)
                .map(|(_, a)| a[1])
        })
        .collect()
}

#[test]
fn a_vertex_program_that_writes_only_x_and_y_leaves_w_at_one() {
    let code = vec![
        mov_imm(4, 0),
        ast(0x70, 4, RZ, 2, false),
        ast(0x80, 4, RZ, 2, false),
    ];
    let p = program(1, &[], &code);
    let s = translate(&p).unwrap_or_else(|e| panic!("{e}"));
    let k = zero_zero_zero_one(&s.spirv).expect("a (0, 0, 0, 1) constant");
    let all = insts(&s.spirv);
    let position: Vec<u32> = all
        .iter()
        .filter(|(o, a)| *o == 71 && a.get(1) == Some(&11) && a.get(2) == Some(&0))
        .map(|(_, a)| a[0])
        .collect();
    let generic: Vec<u32> = all
        .iter()
        .filter(|(o, a)| *o == 71 && a.get(1) == Some(&30))
        .map(|(_, a)| a[0])
        .collect();
    assert_eq!(position.len(), 1);
    assert!(!generic.is_empty());
    assert_eq!(first_stores(&s.spirv, &position), [Some(k)]);
    for first in first_stores(&s.spirv, &generic) {
        assert_eq!(first, Some(k));
    }
}

#[test]
fn a_fragment_program_does_not_get_the_vertex_defaults() {
    let p = program(5, &[], &[]);
    let s = translate(&p).unwrap_or_else(|e| panic!("{e}"));
    assert_eq!(zero_zero_zero_one(&s.spirv), None);
}

#[test]
fn vertex_attributes_read_integers_from_scaled_formats() {
    let p = program(
        1,
        &[],
        &[
            ald(4, 0x80, RZ, 4, false, false),
            ast(0x80, 4, RZ, 4, false),
        ],
    );
    let s = translate(&p).unwrap_or_else(|e| panic!("{e}"));
    dump("vertex_scaled_attribute", &s.spirv);
    assert_eq!(
        count(&s.spirv, 109),
        4,
        "one unsigned conversion per component"
    );
    assert_eq!(
        count(&s.spirv, 110),
        4,
        "one signed conversion per component"
    );
    assert!(
        insts(&s.spirv)
            .iter()
            .any(|(o, a)| *o == 72 && a.get(2) == Some(&35) && a.get(3) == Some(&8)),
        "the unsigned mask at push offset 8"
    );
}

#[test]
fn vertex_attributes_can_fetch_from_bounded_streams() {
    let p = program(
        1,
        &[],
        &[
            ald(4, 0x90, RZ, 4, false, false),
            ast(0x80, 4, RZ, 4, false),
        ],
    );
    let capture = translate_with(
        &program(
            1,
            &[],
            &[
                ald(4, 0x90, RZ, 4, false, false),
                ast(0x70, 4, RZ, 4, false),
            ],
        ),
        &Options {
            pos_capture: true,
            host: relift_gpu_nv::translate::HostProfile::nvidia(),
            ..Options::default()
        },
    )
    .unwrap_or_else(|e| panic!("{e}"));
    common::validate(&capture.spirv);
    assert!(
        insts(&capture.spirv)
            .iter()
            .any(|(op, a)| *op == 71 && a.get(1) == Some(&1) && a.get(2) == Some(&0x461))
    );
    for host in [
        relift_gpu_nv::translate::HostProfile::nvidia(),
        relift_gpu_nv::translate::HostProfile::adreno(),
    ] {
        let name = format!("vertex_bounded_pull_{}", host.name);
        let s = translate_with(
            &p,
            &Options {
                host,
                xfb: Some(point_capture(&[0x20, 0x21, 0x22, 0x23], 16)),
                ..Options::default()
            },
        )
        .unwrap_or_else(|e| panic!("{e}"));
        common::validate(&s.spirv);
        dump(&name, &s.spirv);
        let all = insts(&s.spirv);
        assert!(modes(&s.spirv).contains(&vec![11]));
        assert_eq!(
            all.iter()
                .filter(|(op, a)| *op == 71 && a.get(1) == Some(&1) && a.get(2) == Some(&0x461))
                .count(),
            1,
            "one location 1 pull specialization for all four words"
        );
        assert!(
            all.iter()
                .any(|(op, a)| *op == 72 && a.get(2) == Some(&35) && a.get(3) == Some(&80)),
            "the stream ranges follow the existing 80-byte fixed-state block"
        );
    }
}

/// Trace mode and debug info work in vertex and fragment programs too: the
/// modules validate and write a trace buffer.
#[test]
fn trace_mode_and_debug_info_in_graphics_stages() {
    for stage in [1, 5] {
        let p = program(stage, &[], &[fmul(4, 1, 2), fadd(5, 4, 3)]);
        let o = Options {
            trace: Some(relift_gpu_nv::translate::Trace::parse("nan,inf").unwrap()),
            debug_info: true,
            ..Options::default()
        };
        let s = translate_with(&p, &o).unwrap_or_else(|e| panic!("stage {stage}: {e}"));
        common::validate(&s.spirv);
        let base = if stage == 5 {
            relift_gpu_nv::translate::TRACE_STAGE_WORDS
        } else {
            0
        };
        assert_eq!(s.interface.trace_words, base + 16 + 16 * 5, "stage {stage}");
    }
}

/// LDG.E R4, [R2.64] (32 bits): an address in registers, which no slot or
/// route proves, so a graphics program searches the pool table for it.
fn ldg_reg(d: u64, a: u64) -> [u8; 16] {
    w(
        0x181,
        &[
            (9, 3, 4),
            (16, 8, d),
            (24, 8, a),
            (32, 6, 4),
            (72, 1, 1),
            (73, 3, 4),
            (76, 1, 1),
            (81, 3, 7),
            (84, 3, 1),
            (90, 1, 1),
            (91, 1, 1),
        ],
    )
}

/// Trace mode's `miss` records a global access whose address no pool or
/// slot holds: a vertex program that loads through a register address gets
/// a trace buffer, one without global accesses none, and both validate.
#[test]
fn trace_mode_records_global_misses() {
    let o = Options {
        host: relift_gpu_nv::translate::HostProfile::preset("nvidia").unwrap(),
        trace: Some(relift_gpu_nv::translate::Trace::parse("miss").unwrap()),
        ..Options::default()
    };
    let with = program(1, &[], &[ldg_reg(4, 2)]);
    let s = translate_with(&with, &o).unwrap();
    assert!(s.interface.trace_words > 0, "the load's miss is recorded");
    let without = program(1, &[], &[fmul(4, 1, 2)]);
    let s = translate_with(&without, &o).unwrap();
    assert_eq!(s.interface.trace_words, 0, "nothing to record");
}

/// The decorations of `id`: (decoration, operands).
fn decorations_of(words: &[u32], id: u32) -> Vec<(u32, Vec<u32>)> {
    insts(words)
        .into_iter()
        .filter(|(o, a)| *o == 71 && a[0] == id)
        .map(|(_, a)| (a[1], a[2..].to_vec()))
        .collect()
}

/// The variables decorated `XfbBuffer`, by their `Offset`.
fn capture_vars(words: &[u32]) -> Vec<(u32, u32)> {
    let mut v: Vec<(u32, u32)> = insts(words)
        .iter()
        .filter(|(o, a)| *o == 71 && a.get(1) == Some(&36))
        .map(|(_, a)| {
            let off = decorations_of(words, a[0])
                .into_iter()
                .find(|(d, _)| *d == 35)
                .map_or(u32::MAX, |(_, x)| x[0]);
            (off, a[0])
        })
        .collect();
    v.sort_unstable();
    v
}

/// The capture of the two capturing geometry programs found in a game's
/// GLSLC headers: points in, at most one point out, generic 0 x, y, z and
/// generic 1 x (stride 16), then generic 2 x, y (stride 24), raw select
/// bytes.
fn point_capture(attrs: &[i8], stride: u16) -> XfbLayout {
    XfbLayout::from_glslc(
        true,
        &[XfbGlslcBuffer {
            stride,
            stream: 0,
            attr: attrs.to_vec(),
            first: vec![0; attrs.len()],
            ncomp: vec![1; attrs.len()],
        }],
    )
}

#[test]
fn a_capturing_geometry_program_decorates_its_capture_words() {
    let mut code = handles(0, &[4]);
    code.extend([
        mov_imm(1, 0),
        ald(8, 0x80, 4, 4, false, false),
        ald(12, 0x90, 4, 4, false, false),
        ast(0x80, 8, 1, 4, false),
        ast(0x90, 12, 1, 4, false),
        ast(0xa0, 12, 1, 2, false),
        out(OUT_EMIT, 1, 1),
        out(OUT_FINAL, RZ, 1),
    ]);
    let sph = [(0, 1 << 28), (2, 1 << 24), (3, 1 << 24), (4, 1)];
    let p = program(4, &sph, &code);
    let o = Options {
        xfb: Some(point_capture(&[0x20, 0x21, 0x22, 0x24, 0x28, 0x29], 24)),
        ..Options::default()
    };
    let s = translate_with(&p, &o).unwrap_or_else(|e| panic!("{e}"));
    dump("geometry_xfb", &s.spirv);
    assert_eq!(s.interface.xfb, [(24, 0)]);
    assert!(modes(&s.spirv).contains(&vec![11]));
    assert!(insts(&s.spirv).iter().any(|(o, a)| *o == 17 && a[0] == 53));
    let vars = capture_vars(&s.spirv);
    assert_eq!(vars.iter().map(|v| v.0).collect::<Vec<_>>(), [0, 16]);
    for (_, v) in &vars {
        let d = decorations_of(&s.spirv, *v);
        assert!(d.contains(&(36, vec![0])) && d.contains(&(37, vec![24])));
        assert!(d.iter().any(|(k, x)| *k == 30 && x[0] >= 2));
    }
    let without = translate(&p).unwrap_or_else(|e| panic!("{e}"));
    assert!(without.interface.xfb.is_empty() && capture_vars(&without.spirv).is_empty());
    assert!(!modes(&without.spirv).contains(&vec![11]));
}

#[test]
fn a_capturing_vertex_program_starts_its_capture_words_as_its_outputs() {
    let code = vec![mov_imm(4, 0), ast(0x80, 4, RZ, 2, false)];
    let p = program(1, &[], &code);
    let o = Options {
        xfb: Some(point_capture(&[0x20, 0x21, 0x22, 0x23], 16)),
        ..Options::default()
    };
    let s = translate_with(&p, &o).unwrap_or_else(|e| panic!("{e}"));
    let k = zero_zero_zero_one(&s.spirv).expect("a (0, 0, 0, 1) constant");
    let vars: Vec<u32> = capture_vars(&s.spirv).into_iter().map(|v| v.1).collect();
    assert_eq!(vars.len(), 1);
    assert_eq!(first_stores(&s.spirv, &vars), [Some(k)]);
}

#[test]
fn a_host_without_transform_feedback_captures_a_geometry_program_through_memory() {
    let mut code = handles(0, &[4]);
    code.extend([
        mov_imm(1, 0),
        ald(8, 0x80, 4, 4, false, false),
        ald(12, 0x90, 4, 4, false, false),
        ast(0x80, 8, 1, 4, false),
        ast(0x90, 12, 1, 4, false),
        out(OUT_EMIT, 1, 1),
        out(OUT_FINAL, RZ, 1),
    ]);
    let sph = [(0, 1 << 28), (2, 1 << 24), (3, 1 << 24), (4, 1)];
    let p = program(4, &sph, &code);
    let mut host = relift_gpu_nv::translate::HostProfile::moltenvk();
    host.geometry_shader = true;
    let o = Options {
        host,
        xfb: Some(point_capture(&[0x20, 0x21, 0x22, 0x24], 16)),
        ..Options::default()
    };
    let s = translate_with(&p, &o).unwrap_or_else(|e| panic!("{e}"));
    dump("geometry_xfb_memory", &s.spirv);
    assert_eq!(s.interface.xfb, [(16, 0)]);
    let m = s.interface.xfb_memory.as_ref().expect("the memory path");
    assert_eq!((m.record_bytes, m.slots_per_primitive), (20, 1));
    assert_eq!(m.select, [vec![0x20, 0x21, 0x22, 0x24]]);
    assert!(capture_vars(&s.spirv).is_empty());
    assert!(!modes(&s.spirv).contains(&vec![11]));
    assert!(s.interface.global_store);
}

#[test]
fn a_geometry_program_for_the_compute_back_end_reads_vertices_from_memory() {
    let mut code = handles(0, &[4]);
    code.extend([
        mov_imm(1, 0),
        ald(8, 0x80, 4, 4, false, false),
        ast(0x80, 8, 1, 4, false),
        out(OUT_EMIT, 1, 1),
        out(OUT_FINAL, RZ, 1),
    ]);
    let sph = [(0, 1 << 28), (2, 1 << 24), (3, 1 << 24), (4, 1)];
    let p = program(4, &sph, &code);
    let o = Options {
        gs_compute: true,
        xfb: Some(point_capture(&[0x20, 0x21, 0x22, 0x24], 16)),
        ..Options::default()
    };
    let s = translate_with(&p, &o).unwrap_or_else(|e| panic!("{e}"));
    dump("geometry_compute", &s.spirv);
    assert_eq!(model(&s.spirv), 5);
    assert!(modes(&s.spirv).contains(&vec![17, 64, 1, 1]));
    assert_eq!(count(&s.spirv, 218), 0, "no OpEmitVertex");
    assert!(!builtin(&s.spirv, 7) && !builtin(&s.spirv, 8));
    assert!(builtin(&s.spirv, 28));
    let m = s.interface.xfb_memory.as_ref().expect("the memory path");
    assert_eq!((m.record_bytes, m.slots_per_primitive), (20, 1));
    assert!(s.interface.global_store);
}

/// The push constant member offsets (OpMemberDecorate Offset) a module
/// declares, in order.
fn push_offsets(words: &[u32]) -> Vec<u32> {
    let mut out = Vec::new();
    let mut i = 5;
    while i < words.len() {
        let n = (words[i] >> 16) as usize;
        if words[i] & 0xffff == 72 && n >= 5 && words[i + 3] == 35 {
            out.push(words[i + 4]);
        }
        i += n.max(1);
    }
    out
}

/// A geometry program for the compute back end on a host that mirrors
/// guest memory keeps its own push words from offset 32 (records, table,
/// count, out) and no written-word mask, which only compute programs'
/// stores through a compute base set and which lies after them.
#[test]
fn a_geometry_program_as_compute_keeps_its_push_words_before_the_word_mask() {
    use relift_gpu_nv::translate::{HostProfile, PUSH_WORD_MASK, PUSH_WORD_WINDOW};
    let mut code = handles(0, &[4]);
    code.extend([
        mov_imm(1, 0),
        ald(8, 0x80, 4, 4, false, false),
        ast(0x80, 8, 1, 4, false),
        out(OUT_EMIT, 1, 1),
        out(OUT_FINAL, RZ, 1),
    ]);
    let sph = [(0, 1 << 28), (2, 1 << 24), (3, 1 << 24), (4, 1)];
    let p = program(4, &sph, &code);
    let host = HostProfile::presets()
        .into_iter()
        .find(|h| h.mirror_writes && h.bda)
        .expect("a mirroring preset");
    let o = Options {
        gs_compute: true,
        host,
        xfb: Some(point_capture(&[0x20, 0x21, 0x22, 0x24], 16)),
        ..Options::default()
    };
    let s = translate_with(&p, &o).unwrap_or_else(|e| panic!("{e}"));
    let offs = push_offsets(&s.spirv);
    for at in [32, 40, 48, 56] {
        assert!(offs.contains(&at), "geometry push word at {at}: {offs:?}");
    }
    const { assert!(PUSH_WORD_MASK >= 64 && PUSH_WORD_WINDOW == PUSH_WORD_MASK + 8) };
    assert!(
        !offs.contains(&PUSH_WORD_MASK) && !offs.contains(&PUSH_WORD_WINDOW),
        "{offs:?}"
    );
    assert!(!s.interface.word_mask);
}
#[test]
fn geometry_compute_validates_rows_without_an_emit() {
    let sph = [
        (0, 1 << 28),
        (2, 1 << 24),
        (3, 1 << 24),
        (4, 1),
        (17, 1 << 16),
    ];
    let p = program(4, &sph, &[mov_imm(1, 0)]);
    let o = Options {
        gs_compute: true,
        ..Options::default()
    };
    let e = translate_with(&p, &o)
        .err()
        .expect("accepted unsupported output");
    assert!(e.0.contains("geometry output 0x280"), "{e}");
}
