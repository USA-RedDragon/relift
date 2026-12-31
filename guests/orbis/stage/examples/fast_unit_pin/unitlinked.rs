//! Emit the two trusted FlatPin seals for the detached C fixture only.

use super::{PixelBinding, pin, pixel};
use std::fmt::Write;

fn consumer(out: &mut String, name: &str, p: &PixelBinding) {
    for (suffix, words) in [
        ("header", p.header()),
        ("payload", p.payload()),
        ("code", p.reachable()),
        ("module", p.fragment()),
    ] {
        writeln!(out, "static const uint32_t {name}_{suffix}[] = {{").unwrap();
        for line in words.chunks(8) {
            for word in line {
                write!(out, "0x{word:08x}u,").unwrap();
            }
            out.push('\n');
        }
        out.push_str("};\n");
    }
    let k = p.key();
    writeln!(out, "static const rl_orbis_graphics {name}_row = {{").unwrap();
    writeln!(
        out,
        ".code = {name}_code, .code_bytes = sizeof {name}_code,"
    )
    .unwrap();
    writeln!(
        out,
        ".spv = {name}_module, .spv_bytes = sizeof {name}_module,"
    )
    .unwrap();
    writeln!(out, ".stage = 1, .user_sgprs = {},", k.users).unwrap();
    writeln!(
        out,
        ".rsrc1_mode = {}, .ps_input_addr = {},",
        k.mode, k.inputs
    )
    .unwrap();
    writeln!(
        out,
        ".color_format = {}, .wave_size = {},",
        k.colour, k.wave
    )
    .unwrap();
    writeln!(out, ".requirements = {},", k.requirements).unwrap();
    writeln!(out, ".depth_format = {} }};", k.depth_format).unwrap();
    writeln!(out, "static const rl_fast_ps_pin {name} = {{ &{name}_row,").unwrap();
    for suffix in ["header", "payload", "code"] {
        writeln!(out, "{{ {name}_{suffix}, sizeof {name}_{suffix} / 4 }},").unwrap();
    }
    out.push_str("};\n");
}

#[test]
fn linked_records() {
    let mut out = String::new();
    for mask in [1, 15] {
        let a = pin(mask, mask, &[0x400], false).unwrap();
        let b = pin(mask, mask, &[0x400], false).unwrap();
        let rows = std::slice::from_ref(b.record());
        a.verify(rows, b.pixel(), &[0x400], false).unwrap();
        let other = pixel(mask, 1);
        assert_eq!(a.pixel().fragment(), other.fragment());
        assert_ne!(a.pixel().payload(), other.payload());
        for (label, record) in [("build", a.record()), ("offer", b.record())] {
            writeln!(out, "static const rl_fast_unit_pin ul_{label}{mask} = {{").unwrap();
            writeln!(out, ".adapter = 1, .contract = {},", record.contract).unwrap();
            let g = &record.geometry;
            writeln!(
                out,
                ".groups = {}, .start_valid = {},",
                g.groups, g.start_valid
            )
            .unwrap();
            out.push_str(".slots = {\n");
            for key in record.slots {
                let [v, p] = key.declared;
                let [rv, rp] = key.reserved;
                writeln!(out, "{{ {{ {v}, {p} }}, {{ {rv}, {rp} }} }},").unwrap();
            }
            out.push_str("},\n");
            crate::candidate::payload(&mut out, g).unwrap();
            out.push_str(";\n");
        }
        consumer(&mut out, &format!("ul_ps{mask}"), a.pixel());
        consumer(&mut out, &format!("ul_other{mask}"), &other);
        writeln!(out, "static const rl_fast_unit_link ul_link{mask} = {{").unwrap();
        out.push_str(".version = 1, .control = 0x400, .provoking_last = 0, .key = {");
        for value in a.record().geometry.link_key.unwrap() {
            write!(out, "{value},").unwrap();
        }
        writeln!(
            out,
            "}}, .geometry = &ul_build{mask}, .pixel = &ul_ps{mask} }};"
        )
        .unwrap();
    }
    if let Some(dir) = std::env::var_os("RELIFT_UNIT_LINKED_FIXTURES") {
        let file = std::path::PathBuf::from(dir).join("unit_linked.inc");
        relift_cache::write_if_changed(&file, out.as_bytes()).unwrap();
    }
}
