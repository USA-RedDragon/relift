use super::{Options, emit_checked_sampler as checked_sampler};
use relift_gpu_amdgpu::lower::{Stage, lower_pixel_checked};
use std::fmt::Write;

const LOAD: [u32; 3] = [0xf408_0100, 0xfa00_0040, 0xbf8c_c07f];
const SAMPLE: [u32; 3] = [0xf080_0f08, 0x0022_0802, 0xbf81_0000];
const BODY: [u32; 5] = [
    0x8704_ff04,
    0x3f80_0000,
    0x8805_0405,
    0x8f06_8106,
    0xbe87_0304,
];

fn options() -> Options {
    let mut o = Options::graphics(Stage::Pixel, 2, 0x302);
    o.float_mode = 0xc0;
    o.ieee = false;
    o.wave64 = true;
    o.color_format = 9;
    o
}

fn fixture(body: &[u32]) -> Vec<u32> {
    [&LOAD[..], body, &SAMPLE].concat()
}

#[test]
fn checked_sampler_bind_vectors() {
    let export = [
        0x7e08_0204,
        0x7e0a_0205,
        0x7e0c_0206,
        0x7e0e_0207,
        0xf800_180f,
        0x0706_0504,
        0xbf81_0000,
    ];
    let ops = [
        0xbe84_0305,
        0xbe84_0480,
        0xb004_0000,
        0x9204_0504,
        0x9284_b787,
        0xbe84_0b04,
        0x8704_0504,
        0x8804_0504,
        0x8904_0504,
        0x8f04_0504,
        0x9004_8104,
        0x9304_0504,
        0x8004_0504,
        0x8084_0504,
    ];
    let dir = std::env::var_os("RELIFT_SAMPLER_BIND_DIR").map(std::path::PathBuf::from);
    let mut callbacks = String::new();
    for (row, op) in ops.into_iter().enumerate() {
        let recipe = checked_sampler(&fixture(&[op]), &options(), 3, row).unwrap();
        let code = [&LOAD[..], &[op], &export].concat();
        let (module, sites) = lower_pixel_checked(&code, &options()).unwrap();
        assert_eq!(sites, recipe.sites);
        callbacks.push_str(&recipe.callback);
        if let Some(path) = &dir {
            let bytes: Vec<_> = module.iter().flat_map(|w| w.to_le_bytes()).collect();
            relift_cache::write_if_changed(&path.join(format!("op{row}.spv")), &bytes).unwrap();
        }
    }
    let image = [0xf40c_0200, 0xfa00_0000, 0xbf8c_c07f];
    let edge = [0x8804_ff04, 0x0800_0000, 0x8704_ff04, 0xffff_fffb];
    let border = [0x8804_8404];
    let use0 = &SAMPLE[..2];
    let code = [&image[..], &LOAD, &edge, use0, &border, &SAMPLE].concat();
    let first = checked_sampler(&code, &options(), 6, 20).unwrap();
    let next = checked_sampler(&code, &options(), 8, 21).unwrap();
    assert_eq!(first.sites, next.sites);
    assert_eq!(first.sites.len(), 2);
    assert_eq!(first.sites[0].words, 8);
    assert_eq!(first.sites[1].words, 4);
    if let Some(path) = dir {
        let pair = first.callback + &next.callback;
        let header = path.join("sampler_bind_pair.h");
        relift_cache::write_if_changed(&header, pair.as_bytes()).unwrap();
        relift_cache::write_if_changed(&path.join("ops.h"), callbacks.as_bytes()).unwrap();
    }
}

#[test]
fn checked_sampler_arithmetic() {
    let code = fixture(&BODY);
    let recipe = checked_sampler(&code, &options(), 6, 0).expect("checked sampler arithmetic");
    assert_eq!(recipe.node, 6);
    assert_eq!(recipe.sites.len(), 1);
    assert_eq!(recipe.sites[0].words, 4);
    assert_eq!(recipe.sites[0].offset, 64);
    assert!(recipe.callback.contains("checked_sampler0("));
    let tail = [
        0x7e08_0204,
        0x7e0a_0205,
        0x7e0c_0206,
        0x7e0e_0207,
        0xf800_180f,
        0x0706_0504,
        0xbf81_0000,
    ];
    let inline = [0xb004_0000, 0x9205_9787, 0xbe86_04ff, 0x3f00_0000];
    let literal =
        checked_sampler(&fixture(&inline), &options(), 5, 1).expect("inline sampler arithmetic");
    assert!(literal.sites.is_empty());
    let direct = [&LOAD[..], &inline, &tail].concat();
    let (inline_module, _) = lower_pixel_checked(&direct, &options()).unwrap();
    let export = [&LOAD[..], &BODY, &tail].concat();
    let (module, sites) = lower_pixel_checked(&export, &options()).unwrap();
    assert_eq!(sites, recipe.sites);
    if let Some(path) = std::env::var_os("RELIFT_SAMPLER_MATH_SPV") {
        let bytes: Vec<_> = module.iter().flat_map(|w| w.to_le_bytes()).collect();
        let path = std::path::Path::new(&path);
        relift_cache::write_if_changed(path, &bytes).unwrap();
        let bytes: Vec<_> = inline_module.iter().flat_map(|w| w.to_le_bytes()).collect();
        relift_cache::write_if_changed(&path.with_file_name("inline.spv"), &bytes).unwrap();
    }
}

const VCC_LOAD: [u32; 2] = [0xf404_1a80, 0xfa00_0020];

#[test]
fn checked_sampler_unrelated_vcc_preserves_sites() {
    let code = [&VCC_LOAD[..], &LOAD, &SAMPLE].concat();
    let plan = checked_sampler(&code, &options(), 3, 0).expect("unrelated VCC load");
    assert_eq!(plan.sites.len(), 2);
    assert_eq!((plan.sites[0].offset, plan.sites[0].words), (32, 2));
    assert_eq!((plan.sites[1].offset, plan.sites[1].words), (64, 4));
    for n in 0..4 {
        let read = format!("read_word(data, {}u, &words[{n}])", 49 + n);
        assert!(plan.callback.contains(&read), "{read}");
    }
}

#[test]
fn checked_sampler_vcc_dependencies_and_pending_writes_refused() {
    for src in [106, 107] {
        let code = [&VCC_LOAD[..], &LOAD, &[0x8804_0004 | (src << 8)], &SAMPLE].concat();
        let error = checked_sampler(&code, &options(), 4, 0).err().unwrap();
        assert!(error.contains("wave or special operand"), "{error}");
        let overwrite = [0xf400_0000 | (src << 6), 0xfa00_0030];
        let code = [&VCC_LOAD[..], &overwrite, &LOAD, &SAMPLE].concat();
        let error = checked_sampler(&code, &options(), 4, 0).err().unwrap();
        assert!(error.contains("pending overwrite"), "{error}");
    }
}

#[test]
fn checked_sampler_refusals() {
    for (code, node, reason) in [
        (fixture(&[0x8704_7e04]), 3, "wave"),
        (fixture(&[0x8804_6a04]), 3, "wave"),
        (fixture(&[0x8804_0904]), 3, "unavailable"),
        (fixture(&[0x8804_0104]), 3, "launch"),
        (fixture(&[0xbe84_2d04]), 3, "quad"),
        (fixture(&[0xbf84_0001, 0x8804_0504]), 4, "join"),
        (fixture(&[0x8804_0504]), 2, "use"),
        (
            [&LOAD[..2], &[0x8704_0504, LOAD[2]], &SAMPLE].concat(),
            3,
            "pending",
        ),
        (
            [&LOAD[..2], &[0xbe84_0380, LOAD[2]], &SAMPLE].concat(),
            3,
            "pending",
        ),
    ] {
        let err = checked_sampler(&code, &options(), node, 0).err().unwrap();
        assert!(err.contains(reason), "{reason}: {err}");
    }
}

#[test]
fn checked_sampler_quad_projection() {
    let mut o = options();
    o.ps_input_addr = 0x2b02;
    let mut code = fixture(&[
        0xbefe_0a7e,
        0xd548_0006,
        0x0205_1105,
        0x7d84_0cf9,
        0x0686_8e81,
        0xbeea_2d0e,
        0x8f6a_8c6a,
        0x8807_6a07,
    ]);
    let plan = checked_sampler(&code, &o, 8, 0).expect("single-sample zero quad");
    assert_eq!(plan.code[10], 0x8807_8007);
    code[5] ^= 1;
    let reason = checked_sampler(&code, &o, 8, 0).err().unwrap();
    assert!(reason.contains("mask not proved zero"), "{reason}");
}

#[test]
fn checked_sampler_at_descriptor_use() {
    let mut o = options();
    o.combined_sampler = true;
    o.ps_live_inputs = Some(0x300);
    let prefix = [
        0xf410_0200,
        0xfa00_0000,
        0xbf8c_c07f,
        0xbe9e_047e,
        0xbefe_0a7e,
        0xf09c_0f08,
        0x0082_0402,
        0xbf8c_0000,
    ];
    let sample = [0xf080_0f08, 0x0082_0802, 0xbf8c_0000];
    let end = [
        0xbefe_041e,
        0x7e18_0214,
        0xf800_180f,
        0x0b0c_0a04,
        0xbf81_0000,
    ];
    let arithmetic = [0x8810_a010];
    let repeat = [
        0xbe9a_0385,
        0xf408_0400,
        0xfa00_0040,
        0xbf8c_c07f,
        arithmetic[0],
    ];
    let latch = [0xbe90_0380, 0x809a_811a, 0xbf07_821a, 0xbf85_fff5];
    for (name, body, tail, node) in [
        ("recipe", &arithmetic[..], &[][..], 7),
        ("recipe-turn", &repeat[..], &latch[..], 10),
    ] {
        let code = [&prefix[..], body, &sample, tail, &end].concat();
        let (pixel, rows) = super::CheckedSampler::lower_pixel(&code, &o, 40).expect("recipe use");
        assert_eq!(rows.len(), 2);
        assert!(!pixel.descriptors[0].sampler_recipe);
        assert!(pixel.descriptors[1].sampler_recipe);
        assert_eq!(pixel.descriptors[1].sampler, None);
        let first = rows[0].as_ref().unwrap();
        let second = rows[1].as_ref().unwrap();
        assert_eq!(first.node, 4);
        assert_eq!(second.node, node);
        assert_eq!(second.code, code);
        assert_eq!(second.sites, pixel.sites);
        if let Some(dir) = std::env::var_os("DESCREUSE_DIR") {
            let path = std::path::PathBuf::from(dir).join(name);
            let bytes: Vec<_> = pixel.module.iter().flat_map(|w| w.to_le_bytes()).collect();
            relift_cache::write_if_changed(&path.with_extension("spv"), &bytes).unwrap();
            let callbacks = format!("{}{}", first.callback, second.callback);
            relift_cache::write_if_changed(&path.with_extension("inc"), callbacks.as_bytes())
                .unwrap();
        }
    }
    let retire = [0xbefe_0480, 0xf800_1800, 0, 0xbf81_0000];
    let code = [
        &prefix[..],
        &arithmetic,
        &sample,
        &[0xbf06_8014, end[0], 0xbf85_0004],
        &end[1..],
        &retire,
    ]
    .concat();
    let (pixel, rows) = super::CheckedSampler::lower_pixel(&code, &o, 50).expect("retiring recipe");
    let mut projected = code[..code.len() - retire.len()].to_vec();
    projected.extend([0xf800_1890, 0, 0xbf81_0000]);
    assert_eq!(rows.len(), 2);
    for (slot, node) in [4, 7].into_iter().enumerate() {
        let row = rows[slot].as_ref().unwrap();
        assert_eq!(row.node, node);
        assert_eq!(pixel.descriptors[slot].node, node);
        assert_eq!(pixel.descriptors[slot].binding, 3 + slot as u32);
        assert_eq!(pixel.descriptors[slot].sampler_recipe, slot == 1);
        assert_eq!(row.code, projected);
        assert_eq!(row.sites, pixel.sites);
        assert!(
            row.callback
                .contains(&format!("checked_sampler{}(", 50 + slot))
        );
    }
    if let Some(dir) = std::env::var_os("DESCREUSE_DIR") {
        let path = std::path::PathBuf::from(dir).join("retiring.spv");
        let bytes: Vec<_> = pixel.module.iter().flat_map(|w| w.to_le_bytes()).collect();
        relift_cache::write_if_changed(&path, &bytes).unwrap();
    }
    for (edit, reason) in [
        (&[0xbf06_8000, 0xbf84_0001, arithmetic[0]][..], "join"),
        (&[0x8810_6a10], "special"),
        (&[0xf408_0400, 0xfa00_0040, arithmetic[0]], "pending"),
        (&[0xf400_0400, 0xfa00_0040, LOAD[2]], "spliced sampler"),
    ] {
        let code = [&prefix[..], edit, &sample, &end].concat();
        let err = super::CheckedSampler::lower_pixel(&code, &o, 40)
            .err()
            .unwrap();
        assert!(err.contains(reason), "{err}");
    }
}

#[test]
fn checked_sampler_edge_words() {
    let mut c = String::from("#include <stdint.h>\n#include <stdbool.h>\n#include <stdio.h>\n");
    c.push_str(
        "struct view { uint32_t payload[4], valid, epoch, attempt, version; };
static bool read_word(const void *p, uint32_t id, uint32_t *out) {
    const struct view *v = p;
    if (id < 33 || id >= 37 || !(v->valid & (1u << (id-33))) ||
        v->epoch != 7 || v->attempt != 2 || v->version != 5) return false;
    *out = v->payload[id-33]; return true;
}
",
    );
    let mut calls = String::from("int main(void) { uint32_t out[4];\n");
    let ops = [
        0xbe84_0305,
        0x8704_0504,
        0x8804_0504,
        0x8904_0504,
        0x8f04_0504,
        0x9004_0504,
        0x9304_0504,
        0x8004_0504,
        0x8084_0504,
    ];
    for (row, op) in ops.into_iter().enumerate() {
        let r = checked_sampler(&fixture(&[op]), &options(), 3, row).unwrap();
        c.push_str(&r.callback);
        for (a, b) in [
            (0u32, 0u32),
            (u32::MAX, 1),
            (1, 31),
            (0x8000_0000, 32),
            (0xaaaa_5555, u32::MAX),
        ] {
            let value = [
                b,
                a & b,
                a | b,
                a ^ b,
                a.wrapping_shl(b),
                a.wrapping_shr(b),
                a.wrapping_mul(b),
                a.wrapping_add(b),
                a.wrapping_sub(b),
            ][row];
            writeln!(
                calls,
                "{{ struct view v = {{ {{ {a}u, {b}u, 3, 4 }}, 15, 7, 2, 5 }};"
            )
            .unwrap();
            writeln!(calls, "if (!checked_sampler{row}(&v, read_word, out) || out[0] != {value}u || out[1] != {b}u || out[2] != 3 || out[3] != 4) return {row}+1;").unwrap();
            for change in ["v.valid = 7", "v.epoch--", "v.attempt--", "v.version--"] {
                writeln!(calls, "v.valid=15; v.epoch=7; v.attempt=2; v.version=5; {change}; out[0]=17; out[3]=18;").unwrap();
                writeln!(calls, "if (checked_sampler{row}(&v, read_word, out) || out[0]!=17 || out[3]!=18) return 100+{row};").unwrap();
            }
            calls.push_str("}\n");
        }
    }
    for (row, (body, node, expected)) in [
        (
            vec![0xb004_0000, 0x9205_9787, 0xbe86_04ff, 0x3f00_0000],
            3,
            [0u32, 0x3f80_0000, 0x3f00_0000, 0],
        ),
        (
            vec![0xb004_8000, 0x9205_a19f, 0xbe86_04ff, 0x8000_0001],
            3,
            [0xffff_8000u32, 0xffff_fffe, 0x8000_0001, 0],
        ),
        (
            vec![0x9284_c1bf, 0xbe86_04ff, 0xffff_ffff],
            2,
            [0, 0x8000_0000, u32::MAX, 0],
        ),
        (
            vec![0x9284_81c0, 0xbe86_03ff, 0x7fff_ffff, 0xbe87_0b81],
            3,
            [0, 0, 0x7fff_ffff, 0x8000_0000],
        ),
        (
            vec![0xb004_7fff, 0x9205_81a0, 0x8f06_9f81, 0xbe87_0380],
            4,
            [0x7fff, 0, 0x8000_0000, 0],
        ),
        (
            vec![0xbe84_03c1, 0x9205_8090, 0xbe86_04c1],
            3,
            [u32::MAX, 0xffff, u32::MAX, u32::MAX],
        ),
    ]
    .into_iter()
    .enumerate()
    {
        let idx = row + 40;
        let code = [body.as_slice(), &SAMPLE].concat();
        let r = checked_sampler(&code, &options(), node, idx).expect("inline sampler pair");
        assert!(r.sites.is_empty());
        c.push_str(&r.callback);
        writeln!(
            calls,
            "if (!checked_sampler{idx}(NULL, NULL, out)) return 220;"
        )
        .unwrap();
        for (slot, word) in expected.into_iter().enumerate() {
            writeln!(calls, "if (out[{slot}]!={word}u) return {idx};").unwrap();
        }
    }
    let r = checked_sampler(&fixture(&BODY), &options(), 6, 99).unwrap();
    c.push_str(&r.callback);
    calls.push_str(
        "struct view v = { { UINT32_MAX, 0, 0x1fc00000, 0 }, 15, 7, 2, 5 };
if (!checked_sampler99(&v, read_word, out)) return 200;
for (int i=0; i<4; i++) if (out[i]!=0x3f800000) return 201;
return 0; }\n",
    );
    c.push_str(&calls);
    let dir = std::env::temp_dir().join(format!("relift-sampler-{}", std::process::id()));
    std::fs::create_dir(&dir).unwrap();
    let source = dir.join("proof.c");
    let exe = dir.join("proof");
    relift_cache::write_if_changed(&source, c.as_bytes()).unwrap();
    let build = relift_proc::command("cc")
        .args(["-std=c11", "-Wall", "-Wextra", "-Werror"])
        .arg(&source)
        .arg("-o")
        .arg(&exe)
        .output()
        .unwrap();
    let run = build
        .status
        .success()
        .then(|| relift_proc::command(&exe).status().unwrap());
    std::fs::remove_dir_all(dir).unwrap();
    assert!(
        build.status.success(),
        "{}",
        String::from_utf8_lossy(&build.stderr)
    );
    let status = run.unwrap();
    assert!(status.success(), "{status}");
}
