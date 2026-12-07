//! wut's GX2 samples (devkitPro wiiu-examples `graphics/gx2/gx2_triangle`
//! and `gx2_gyro_cube`): their programs' microcode words, as the `.gsh`
//! files carry them, list as the samples' `.vsh`/`.psh` sources spell them,
//! translate to valid SPIR-V and compute what the sources say.
//!
//! With `RELIFT_WUT_SAMPLES=<wiiu-examples>/graphics/gx2` the `.gsh` files
//! themselves are parsed and their listings compared with the `.vsh`/`.psh`
//! files line by line.

mod common;

use common::*;
use relift_gpu_r700::translate::{KAT_OUT, KAT_POSITION, Options, Stage};
use relift_gpu_r700::{decode, gfd, listing, translate};

const TRI_VS: [u32; 6] = [
    0x00000000, 0x09800000, 0x0001203c, 0x94000688, 0x0000c000, 0x14200688,
];
const PS: [u32; 2] = [0x00000000, 0x94200688];

/// The gyro cube's vertex program: 4 CF slots, then the ALU clause at
/// slot 32.
fn cube_vs() -> Vec<u32> {
    let mut w = vec![
        0x00000000, 0x09800000, 0x00000020, 0xa03c0000, 0x0000a03c, 0x94000688, 0x00014000,
        0x14200688,
    ];
    w.resize(64, 0);
    w.extend([
        0x00206c01, 0x00000080, 0x00a06c01, 0x20000080, 0x01206c01, 0x40000080, 0x81a06c01,
        0x60000080, 0x00204801, 0x0fe200fe, 0x00a04801, 0x2fe204fe, 0x01204801, 0x4fe208fe,
        0x81a04801, 0x6fe20cfe, 0x00202401, 0x0fe200fe, 0x00a02401, 0x2fe204fe, 0x01202401,
        0x4fe208fe, 0x81a02401, 0x6fe20cfe, 0x00200001, 0x002200fe, 0x00a00001, 0x202204fe,
        0x01200001, 0x402208fe, 0x81a00001, 0x60220cfe,
    ]);
    w
}

const TRI_VS_LIST: &str = "\
00 CALL_FS NO_BARRIER
01 EXP_DONE: POS0, R2.xyzw
02 EXP_DONE: PARAM0, R1.xyzw NO_BARRIER
END_OF_PROGRAM
";

const PS_LIST: &str = "\
00 EXP_DONE: PIX0, R0.xyzw
END_OF_PROGRAM
";

/// As `shader.vsh` spells it, except that PV names the group it comes
/// from (PV1 in group 2), as AMD's listings do; the sample's hand-written
/// source writes PV0 throughout.
const CUBE_VS_LIST: &str = "\
00 CALL_FS NO_BARRIER
01 ALU: ADDR(32) CNT(16)
    0  x: MUL    ____, R1.w, C3.x
       y: MUL    ____, R1.w, C3.y
       z: MUL    ____, R1.w, C3.z
       w: MUL    ____, R1.w, C3.w
    1  x: MULADD R127.x, R1.z, C2.x, PV0.x
       y: MULADD R127.y, R1.z, C2.y, PV0.y
       z: MULADD R127.z, R1.z, C2.z, PV0.z
       w: MULADD R127.w, R1.z, C2.w, PV0.w
    2  x: MULADD R127.x, R1.y, C1.x, PV1.x
       y: MULADD R127.y, R1.y, C1.y, PV1.y
       z: MULADD R127.z, R1.y, C1.z, PV1.z
       w: MULADD R127.w, R1.y, C1.w, PV1.w
    3  x: MULADD R1.x, R1.x, C0.x, PV2.x
       y: MULADD R1.y, R1.x, C0.y, PV2.y
       z: MULADD R1.z, R1.x, C0.z, PV2.z
       w: MULADD R1.w, R1.x, C0.w, PV2.w
02 EXP_DONE: POS0, R1.xyzw
03 EXP_DONE: PARAM0, R2.xyzw NO_BARRIER
END_OF_PROGRAM
";

#[test]
fn listings() {
    assert_eq!(listing(&decode(&TRI_VS).unwrap()), TRI_VS_LIST);
    assert_eq!(listing(&decode(&PS).unwrap()), PS_LIST);
    assert_eq!(listing(&decode(&cube_vs()).unwrap()), CUBE_VS_LIST);
}

fn vs_options(semantics: &[u32]) -> Options {
    Options {
        stage: Stage::Vertex,
        num_gprs: 3,
        clause_temps: 4,
        vtx_semantics: semantics.to_vec(),
        param_semantics: vec![0],
        ps_inputs: Vec::new(),
        kat: false,
        fetch: None,
        set: 0,
        locations: None,
        color_exports: Default::default(),
        raw_exports: None,
    }
}

/// Graphics-form translations validate.
#[test]
fn translations_validate() {
    for (w, o) in [
        (TRI_VS.to_vec(), vs_options(&[0, 1])),
        (cube_vs(), vs_options(&[0, 1])),
        (
            PS.to_vec(),
            Options {
                stage: Stage::Pixel,
                num_gprs: 1,
                clause_temps: 4,
                vtx_semantics: Vec::new(),
                param_semantics: Vec::new(),
                ps_inputs: vec![relift_gpu_r700::translate::PsInput::of(0x100)],
                kat: false,
                fetch: None,
                set: 0,
                locations: None,
                color_exports: Default::default(),
                raw_exports: None,
            },
        ),
    ] {
        let spv = translate(&decode(&w).unwrap(), &o).unwrap();
        spirv_val(&spv);
    }
}

/// The cube's vertex program is `uModelViewProj * aPosition` (C0..C3 are
/// the matrix columns, R1 the position) by MUL then three MULADDs, each
/// rounded on its own; the colour (R2) passes through.
#[test]
fn cube_transform() {
    let cols: [[f32; 4]; 4] = [
        [0.5, -1.25, 3.0, 0.0],
        [2.0, 0.75, -0.5, 1.0],
        [-3.5, 1.5, 0.25, 2.0],
        [0.1, 0.2, 0.3, 1.0],
    ];
    let pos = [1.5f32, -2.0, 0.7, 1.0];
    let colour = [0.25f32, 0.5, 0.75, 1.0];
    let mut o = vs_options(&[0, 1]);
    o.kat = true;
    let bits = |v: [f32; 4]| v.map(f32::to_bits);
    let inp = Inputs {
        io: vec![(0, bits(pos)), (1, bits(colour))],
        cfile: (0..4).map(|k| (k as u32, bits(cols[k]))).collect(),
        ..Inputs::default()
    };
    let out = run(&cube_vs(), &o, &inp);
    let mut want = [0f32; 4];
    for (e, w) in want.iter_mut().enumerate() {
        // MUL's zero rule changes nothing here: no factor is zero.
        let mut acc = pos[3] * cols[3][e];
        for k in [2, 1, 0] {
            acc += pos[k] * cols[k][e];
        }
        *w = acc;
    }
    assert_eq!(out[KAT_POSITION as usize], bits(want));
    assert_eq!(out[KAT_OUT as usize], bits(colour));
}

/// The triangle's programs pass position and colour through.
#[test]
fn triangle_passes_through() {
    let mut o = vs_options(&[0, 1]);
    o.kat = true;
    let inp = Inputs {
        io: vec![(0, [1, 2, 3, 4]), (1, [5, 6, 7, 8])],
        ..Inputs::default()
    };
    let out = run(&TRI_VS, &o, &inp);
    assert_eq!(out[KAT_POSITION as usize], [5, 6, 7, 8]);
    assert_eq!(out[KAT_OUT as usize], [1, 2, 3, 4]);
}

/// Builds a GFD file with one vertex and one pixel shader the way the
/// GX2 tools lay one out (wut `libgfd`): header blocks with their pointer
/// fields tagged and listed in a relocation trailer.
fn synth_gfd(vs: &[u32], ps: &[u32]) -> Vec<u8> {
    fn be(v: &mut [u8], at: usize, x: u32) {
        v[at..at + 4].copy_from_slice(&x.to_be_bytes());
    }
    fn block(out: &mut Vec<u8>, ty: u32, data: &[u8]) {
        for w in [0x424C_4B7Bu32, 0x20, 1, 0, ty, data.len() as u32, 0, 0] {
            out.extend(w.to_be_bytes());
        }
        out.extend(data);
    }
    // Header data, then strings and records, then the patch table and
    // the trailer.
    fn header(size: usize, fill: impl Fn(&mut Vec<u8>, &mut Vec<u32>)) -> Vec<u8> {
        let mut d = vec![0u8; size];
        let mut patches = Vec::new();
        fill(&mut d, &mut patches);
        let table = d.len();
        for p in &patches {
            d.extend((0xD060_0000 | p).to_be_bytes());
        }
        let mut t = vec![0u8; 0x28];
        be(&mut t, 0, 0x7D42_4C4B);
        be(&mut t, 4, 0x28);
        be(&mut t, 0x20, patches.len() as u32);
        be(&mut t, 0x24, 0xD060_0000 | table as u32);
        d.extend(t);
        d
    }
    let le = |w: &[u32]| w.iter().flat_map(|x| x.to_le_bytes()).collect::<Vec<u8>>();
    let vsh = header(0x134, |d, p| {
        be(d, 0, 3); // sq_pgm_resources_vs: 3 GPRs
        be(d, 0xC, 1); // num_spi_vs_out_id
        be(d, 0x10, 0xffff_ff00); // spi_vs_out_id[0]: semantic 0
        be(d, 0x40, 2); // num_sq_vtx_semantic
        be(d, 0x44, 0);
        be(d, 0x48, 1);
        be(d, 0xD0, 4 * vs.len() as u32);
        be(d, 0x104, 2); // attribVarCount
        let recs = d.len();
        d.resize(recs + 0x20, 0);
        let names = d.len();
        d.extend(b"aColour\0aPosition\0\0\0");
        for (k, (name, loc)) in [(names, 0u32), (names + 8, 1)].iter().enumerate() {
            let r = recs + 0x10 * k;
            be(d, r, 0xCA70_0000 | *name as u32);
            be(d, r + 4, 9);
            be(d, r + 0xC, *loc);
            p.push(r as u32);
        }
        be(d, 0x108, 0xD060_0000 | recs as u32);
        p.push(0x108);
    });
    let psh = header(0xE8, |d, _| {
        be(d, 0, 1);
        be(d, 0x10, 1);
        be(d, 0x14, 0x100);
        be(d, 0xA4, 4 * ps.len() as u32);
    });
    let mut f = Vec::new();
    for w in [0x4766_7832u32, 0x20, 7, 1, 2, 0, 0, 0] {
        f.extend(w.to_be_bytes());
    }
    block(&mut f, 3, &vsh);
    block(&mut f, 5, &le(vs));
    block(&mut f, 6, &psh);
    block(&mut f, 7, &le(ps));
    block(&mut f, 1, &[]);
    f
}

#[test]
fn gfd_parse() {
    let f = gfd::parse(&synth_gfd(&TRI_VS, &PS)).unwrap();
    assert_eq!(f.vertex_shaders.len(), 1);
    assert_eq!(f.pixel_shaders.len(), 1);
    let vs = &f.vertex_shaders[0];
    assert_eq!(vs.program, TRI_VS);
    assert_eq!(vs.mode, gfd::Mode::UniformRegister);
    let names: Vec<(&str, u32)> = vs
        .attrib_vars
        .iter()
        .map(|a| (a.name.as_str(), a.location))
        .collect();
    assert_eq!(names, [("aColour", 0), ("aPosition", 1)]);
    let o = Options::vertex(vs);
    assert_eq!(o.vtx_semantics, [0, 1]);
    assert_eq!(o.param_semantics[0], 0);
    assert_eq!(o.num_gprs, 3);
    let ps = &f.pixel_shaders[0];
    assert_eq!(ps.program, PS);
    let o = Options::pixel(ps);
    assert_eq!(o.ps_inputs.len(), 1);
    assert_eq!(o.ps_inputs[0].semantic, 0);
    // A pointer outside the patch table is refused.
    let mut bad = synth_gfd(&TRI_VS, &PS);
    let at = 0x40 + 0xE0; // uniformBlocks pointer of the vertex header
    bad[at..at + 4].copy_from_slice(&0xD060_0010u32.to_be_bytes());
    bad[0x40 + 0xDC..0x40 + 0xE0].copy_from_slice(&1u32.to_be_bytes());
    assert!(gfd::parse(&bad).is_err());
}

/// Strips a GX2 assembler source to its instruction lines, spelled as the
/// listing spells them: comments and blank lines dropped, a bare export
/// register given `.xyzw`, and `PVn` names left to the caller.
fn source_lines(src: &str) -> Vec<String> {
    src.lines()
        .map(|l| l.split(';').next().unwrap_or("").trim_end())
        .filter(|l| !l.trim().is_empty())
        .map(|l| {
            if l.contains("EXP") {
                let mut parts: Vec<String> = l.split(", ").map(str::to_string).collect();
                if let Some(last) = parts.last_mut() {
                    let (reg, rest) = last.split_once(' ').unwrap_or((last.as_str(), ""));
                    if !reg.contains('.') {
                        *last =
                            format!("{reg}.xyzw{}{rest}", if rest.is_empty() { "" } else { " " });
                    }
                }
                parts.join(", ")
            } else {
                l.to_string()
            }
        })
        .collect()
}

fn strip_pv(s: &str) -> String {
    let mut out = String::new();
    let mut it = s.chars().peekable();
    while let Some(c) = it.next() {
        out.push(c);
        if c == 'V' && out.ends_with("PV") {
            while it.peek().is_some_and(char::is_ascii_digit) {
                it.next();
            }
        }
    }
    out
}

/// The real `.gsh` files against their `.vsh`/`.psh` sources (needs
/// RELIFT_WUT_SAMPLES).
#[test]
fn wut_sample_files() {
    let Some(dir) = std::env::var_os("RELIFT_WUT_SAMPLES") else {
        eprintln!("RELIFT_WUT_SAMPLES unset: sample files not compared");
        return;
    };
    let dir = std::path::PathBuf::from(dir);
    for (sample, base) in [
        ("gx2_triangle", "pos_col_shader"),
        ("gx2_gyro_cube", "shader"),
    ] {
        let gsh =
            std::fs::read(dir.join(sample).join("content").join(format!("{base}.gsh"))).unwrap();
        let f = gfd::parse(&gsh).unwrap();
        for (ext, list, o) in [
            (
                "vsh",
                listing(&decode(&f.vertex_shaders[0].program).unwrap()),
                Options::vertex(&f.vertex_shaders[0]),
            ),
            (
                "psh",
                listing(&decode(&f.pixel_shaders[0].program).unwrap()),
                Options::pixel(&f.pixel_shaders[0]),
            ),
        ] {
            let src =
                std::fs::read_to_string(dir.join(sample).join(format!("{base}.{ext}"))).unwrap();
            let want: Vec<String> = source_lines(&src).iter().map(|l| strip_pv(l)).collect();
            let got: Vec<String> = list.lines().map(strip_pv).collect();
            assert_eq!(got, want, "{sample} {ext}");
            let p = if ext == "vsh" {
                &f.vertex_shaders[0].program
            } else {
                &f.pixel_shaders[0].program
            };
            spirv_val(&translate(&decode(p).unwrap(), &o).unwrap());
        }
    }
}
