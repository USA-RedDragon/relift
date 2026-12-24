//! The programs PSL1GHT's rsxtest samples (MIT) build with rsx-cgc, kept as
//! fixtures: each decodes, re-encodes to its own words, lists as the
//! committed listing, and translates (both forms) without an unsupported
//! instruction. `RELIFT_NV40_BLESS=1` rewrites the listings;
//! `RELIFT_NV40_COVERAGE=1` prints the opcode use.

mod common;

use relift_gpu_nv40::{Options, Program, cgbin, decode, disasm, fp, translate, vp};
use std::collections::BTreeMap;
use std::path::PathBuf;

const FIXTURES: [&str; 10] = [
    "diffuse_specular_shader.vpo",
    "diffuse_specular_shader.fpo",
    "vpshader_dbgfont.vpo",
    "fpshader_dbgfont.fpo",
    "bump.vpo",
    "bump.fpo",
    "emissive.vpo",
    "emissive.fpo",
    "vpconst.vpo",
    "vpconst_fp.fpo",
];

fn dir() -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("tests/fixtures")
}

fn options(c: &cgbin::Container<'_>, kat: bool) -> Options {
    let mut o = if kat {
        Options::kat()
    } else {
        Options::default()
    };
    o.fp_color_h0 = c.fp_flags & 4 != 0;
    o.fp_depth = c.fp_flags & 2 != 0 || kat;
    o.fp_colors = 1;
    o
}

#[test]
fn samples_decode_list_and_translate() {
    let mut uses: BTreeMap<String, usize> = BTreeMap::new();
    let bless = std::env::var_os("RELIFT_NV40_BLESS").is_some();
    for name in FIXTURES {
        let bytes = std::fs::read(dir().join(name)).expect(name);
        let c = cgbin::parse(&bytes).expect(name);
        let p = decode(&bytes).expect(name);
        match &p {
            Program::Vertex(v) => {
                assert!(
                    v.insts.last().is_some_and(|i| i.last),
                    "{name}: no last bit"
                );
                for (k, i) in v.insts.iter().enumerate() {
                    assert_eq!(vp::encode_inst(i), i.words, "{name} instruction {k}");
                    if i.vec_op != vp::VEC_NOP {
                        *uses
                            .entry(format!("vp vec {}", vp::VEC_OPS[i.vec_op as usize]))
                            .or_default() += 1;
                    }
                    if i.sca_op != vp::SCA_NOP {
                        *uses
                            .entry(format!("vp sca {}", vp::SCA_OPS[i.sca_op as usize]))
                            .or_default() += 1;
                    }
                }
            }
            Program::Fragment(f) => {
                assert!(f.insts.last().is_some_and(|i| i.end), "{name}: no end bit");
                for (k, i) in f.insts.iter().enumerate() {
                    if !i.flow {
                        assert_eq!(fp::encode_inst(i), i.words, "{name} instruction {k}");
                    }
                    let n = if i.flow {
                        fp::FLOW_OPS[i.op as usize]
                    } else {
                        fp::OPS[i.op as usize]
                    };
                    *uses.entry(format!("fp {n}")).or_default() += 1;
                }
            }
        }
        let text = disasm(&p);
        let golden = dir().join(format!("{name}.txt"));
        if bless {
            relift_cache::write_if_changed(&golden, text.as_bytes()).expect("bless");
        }
        let want = std::fs::read_to_string(&golden).expect("listing");
        assert_eq!(text, want, "{name} listing");
        for kat in [false, true] {
            let spv = translate(&p, &options(&c, kat))
                .unwrap_or_else(|e| panic!("{name} (kat {kat}): {e}"));
            common::spirv_val(&spv);
        }
    }
    if std::env::var_os("RELIFT_NV40_COVERAGE").is_some() {
        for (k, n) in &uses {
            eprintln!("{k}\t{n}");
        }
    }
}

#[test]
fn container_fields() {
    let bytes = std::fs::read(dir().join("diffuse_specular_shader.vpo")).unwrap();
    let c = cgbin::parse(&bytes).unwrap();
    assert_eq!(c.profile, cgbin::Profile::Vertex);
    assert_eq!(c.ucode.len() % 16, 0);
    assert!(
        c.parameters.iter().any(|p| p.res == 3),
        "an attribute input"
    );
    let bytes = std::fs::read(dir().join("vpconst_fp.fpo")).unwrap();
    let c = cgbin::parse(&bytes).unwrap();
    assert_eq!(c.profile, cgbin::Profile::Fragment);
    assert_eq!(c.ucode.len(), 16);
    assert!(cgbin::parse(&bytes[..8]).is_err());
}
