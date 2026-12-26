//! Round trips through devkitPro picasso: each fixture in
//! `tests/fixtures` is assembled, parsed, listed, rebuilt as picasso source
//! by `relift_gpu_pica::source`, assembled again with `-n` and compared.
//! Without picasso they fail with the paths searched (set
//! `RELIFT_PICASSO` or `DEVKITPRO`).

mod common;

use common::*;
use relift_gpu_pica::decode::Kind;
use relift_gpu_pica::isa::Format;
use relift_gpu_pica::shbin::{Constant, Semantic, Stage};
use relift_gpu_pica::translate::Options;
use relift_gpu_pica::{Shbin, listing, parse, source, translate};

fn build(name: &str, text: &str, no_nop: bool) -> Shbin {
    let bytes = assemble(name, text, no_nop).unwrap_or_else(|e| panic!("{name}: {e}"));
    parse(&bytes).unwrap_or_else(|e| panic!("{name}: {e}"))
}

/// The program words with the operand descriptor field cleared (picasso
/// may number descriptors differently for the same instructions).
fn no_desc(sh: &Shbin) -> Vec<u32> {
    sh.program
        .code
        .iter()
        .map(|&w| match relift_gpu_pica::decode_word(w) {
            Some(i) if matches!(i.opcode.format, Format::F5 | Format::F5i) => w & !0x1f,
            Some(i) if i.desc_index().is_some() => w & !0x7f,
            _ => w,
        })
        .collect()
}

#[test]
fn fixtures_round_trip() {
    let fx = fixtures();
    assert!(fx.len() >= 5, "fixtures");
    for (name, text) in fx {
        let a = build(&name, &text, false);
        let src = source(&a).unwrap_or_else(|e| panic!("{name}: {e}"));
        let b = build(&format!("{name}.again"), &src, true);
        assert_eq!(no_desc(&a), no_desc(&b), "{name}: words\n{src}");
        assert_eq!(listing(&a.program), listing(&b.program), "{name}: listing");
        let (da, db) = (&a.dvles[0], &b.dvles[0]);
        assert_eq!(da.stage, db.stage, "{name}");
        assert_eq!((da.main, da.endmain), (db.main, db.endmain), "{name}");
        assert_eq!(da.input_mask, db.input_mask, "{name}");
        assert_eq!(da.outputs, db.outputs, "{name}");
        assert_eq!(da.outmap(), db.outmap(), "{name}");
        assert_eq!(da.constants, db.constants, "{name}");
        assert_eq!(
            (da.gsh_mode, da.gsh_fixed_vtx_start, da.gsh_fixed_vtx_num),
            (db.gsh_mode, db.gsh_fixed_vtx_start, db.gsh_fixed_vtx_num),
            "{name}"
        );
    }
}

#[test]
fn every_opcode_is_in_a_fixture() {
    let mut seen = std::collections::BTreeSet::new();
    for (name, text) in fixtures() {
        let sh = build(&name, &text, false);
        for i in sh.program.decode_all().expect("decode") {
            seen.insert(i.op());
        }
    }
    let all: Vec<_> = relift_gpu_pica::isa::ops()
        .into_iter()
        .map(|(_, o)| o.op)
        .collect();
    let missing: Vec<_> = all.iter().filter(|o| !seen.contains(o)).collect();
    assert!(missing.is_empty(), "no fixture holds {missing:?}");
}

#[test]
fn fixtures_translate() {
    for (name, text) in fixtures() {
        let sh = build(&name, &text, false);
        let d = &sh.dvles[0];
        for kat in [false, true] {
            let r = translate(&sh.program, &Options::of(d, kat));
            spirv_val(&r.unwrap_or_else(|e| panic!("{name} ({:?}): {e}", d.stage)));
        }
    }
}

#[test]
fn listing_spelling() {
    let text = "\
.constf k(1.0, 2.0, 0.5, -1.0)
.fvec m[4]
.in p v0
.out o position
.proc main
\tmova a0.y, k.w
\tdp4 r0.x, m[a0.y+1], p
\tmad r1.yz, -p.zzxx, k.yx, r0
\tsge r2, p, k
\tend
.end
";
    let sh = build("spelling", text, false);
    assert_eq!(
        listing(&sh.program),
        "   0: mova a0.y, c95.w\n\
         \x20  1: dp4 r0.x, c1[a0.y], v0\n\
         \x20  2: mad r1.yz, -v0.zzx, c95.x, r0\n\
         \x20  3: sge r2, v0, c95\n\
         \x20  4: end\n"
    );
    let d = &sh.dvles[0];
    assert_eq!(
        d.constants,
        vec![Constant::Float {
            reg: 95,
            value: [0x3f_0000, 0x40_0000, 0x3e_0000, 0xbf_0000]
        }]
    );
    assert_eq!(d.outputs[0].semantic, Semantic::Position);
    assert_eq!(
        d.uniforms
            .iter()
            .map(|u| u.name.as_str())
            .collect::<Vec<_>>(),
        ["p", "m"]
    );
}

#[test]
fn picasso_program_runs() {
    let text = "\
.constf k(1.0, 2.0, 0.0, -1.0)
.consti n(3, 0, 1, 0)
.in a v0
.out o position
.proc twice
\tadd r1, r1, r1
.end
.proc main
\tmov r1, k.x
\tfor n
\t\tcall twice
\t.end
\tcmp k.zz, lt, gt, a
\tifc cmp.x
\t\tmul r1, k.y, r1
\t.end
\tmov o, r1
\tend
.end
";
    let sh = build("runs", text, false);
    let d = &sh.dvles[0];
    let spv = translate(&sh.program, &Options::of(d, true)).expect("translate");
    spirv_val(&spv);
    let m = relift_gpu_spvi::Module::parse(&spv);
    let base = Inputs {
        c: vec![(95, [ONE, TWO, 0, fb(-1.0)])],
        i: vec![(3, [3, 0, 1, 0])],
        ..Inputs::default()
    };
    let i_of = |c: &Constant| match *c {
        Constant::Int { reg, .. } => reg,
        _ => 99,
    };
    assert!(d.constants.iter().any(|c| i_of(c) == 3));
    let mut pos = base.clone();
    pos.v = vec![(0, [ONE, ONE, 0, 0])];
    let mut neg = base;
    neg.v = vec![(0, [fb(-1.0), ONE, 0, 0])];
    assert_eq!(run_module(&m, &pos).o[0], [fb(32.0); 4]);
    assert_eq!(run_module(&m, &neg).o[0], [fb(16.0); 4]);
}

#[test]
fn geometry_fixture_decodes_emission() {
    let (_, text) = fixtures()
        .into_iter()
        .find(|(n, _)| n == "geometry")
        .expect("geometry fixture");
    let sh = build("geometry", &text, false);
    let sets: Vec<_> = sh
        .program
        .decode_all()
        .unwrap()
        .into_iter()
        .filter_map(|i| match i.kind {
            Kind::Setemit { vtx, prim, winding } => Some((vtx, prim, winding)),
            _ => None,
        })
        .collect();
    assert_eq!(
        sets,
        [
            (0, false, false),
            (1, false, false),
            (2, true, false),
            (2, true, true)
        ]
    );
    assert_eq!(sh.dvles[0].stage, Stage::Geometry);
}

type Uniforms = Vec<(u32, [u32; 4])>;

/// The geometry fixtures as picasso assembles them, run in the geometry
/// form with the gather table `cmd` builds for each mode.
#[test]
fn geometry_fixtures_emit_through_the_gather_table() {
    use relift_gpu_pica::shbin::GshMode;
    use relift_gpu_pica::translate::PLACED_PASS;
    let f = |x: f32| x.to_bits();
    for (name, text) in fixtures() {
        let sh = build(&name, &text, false);
        let d = &sh.dvles[0];
        if d.stage != Stage::Geometry {
            continue;
        }
        let regs = relift_gpu_pica::translate::out_regs(&d.outputs);
        let rec = |k: usize| -> [[u32; 4]; 16] {
            let mut r = [[0; 4]; 16];
            r[0] = [f(k as f32), f(1.0), 0, f(1.0)];
            r[1] = [f(0.5), f(k as f32), 0, f(1.0)];
            r
        };
        let records: Vec<_> = (0..5).map(rec).collect();
        let (gather, mut uniforms, tris): (Vec<u32>, Uniforms, usize) = match d.gsh_mode {
            GshMode::Point => (
                vec![
                    1,
                    PLACED_PASS,
                    5,
                    0,
                    2,
                    6,
                    0,
                    0,
                    1,
                    1,
                    2,
                    16,
                    3,
                    17,
                    4,
                    32,
                    5,
                    33,
                ],
                vec![],
                2,
            ),
            GshMode::Variable => (
                vec![
                    1,
                    PLACED_PASS,
                    5,
                    0,
                    2,
                    6,
                    16,
                    1 << 31,
                    17,
                    0,
                    18,
                    1,
                    19,
                    16,
                    20,
                    17,
                    23,
                    48,
                ],
                vec![],
                2,
            ),
            GshMode::Fixed => {
                let mut g = vec![1, PLACED_PASS, 5, 0, 2, 8];
                for k in 0..4u32 {
                    g.extend([16 + 3 * k, 16 * k, 17 + 3 * k, 16 * k + 1]);
                }
                (g, vec![(24, [f(0.25), 0, 0, 0])], 2)
            }
            GshMode::Other(m) => panic!("{name}: mode {m}"),
        };
        for c in &d.constants {
            if let Constant::Float { reg, value } = *c {
                uniforms.push((u32::from(reg), value.map(relift_gpu_pica::f24::to_f32)));
            }
        }
        let (w, _) = run_geometry(
            &sh.program,
            d.main,
            &d.outputs,
            &uniforms,
            &records,
            &gather,
        );
        let rw = relift_gpu_pica::translate::RECORD_WORDS as usize;
        let p = u32::from(regs[0]) as usize * 4;
        let made = (0..3 * tris).filter(|&v| w[v * rw + p + 3] != 0).count();
        assert_eq!(made, 3 * tris, "{name}: {tris} triangles with w set");
    }
}

#[test]
fn a_missing_picasso_names_every_path_it_searched() {
    let e = find_picasso(&[
        ("$RELIFT_PICASSO".into(), None),
        (
            "the default".into(),
            Some(std::path::PathBuf::from("/nonexistent/devkitpro/picasso")),
        ),
    ])
    .unwrap_err();
    assert!(e.starts_with("picasso not found"), "{e}");
    assert!(e.contains("$RELIFT_PICASSO (unset)"), "{e}");
    assert!(
        e.contains("the default = /nonexistent/devkitpro/picasso"),
        "{e}"
    );
}
