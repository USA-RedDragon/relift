use super::{BASE, Graph};
use relift_gpu_amdgpu::lower::CheckedSite;
use std::fmt::Write;
use std::path::PathBuf;

fn generate() -> String {
    let mut c = String::from("static unsigned math_arity(uint32_t op)\n{\n    switch (op) {\n");
    let mut flags = String::from("static bool math_carry(uint32_t op)\n{\n    switch (op) {\n");
    let mut needs =
        String::from("static bool math_needs_carry(uint32_t op)\n{\n    switch (op) {\n");
    let mut body = String::from(
        "static bool math_eval(uint32_t op, uint64_t v1, uint64_t v2, uint64_t v3, uint32_t *out)\n{\n    switch (op) {\n",
    );
    for (j, &(name, output)) in CheckedSite::MATH_OPS.iter().enumerate() {
        let mut graph = Graph::default();
        let wide = name == "S_LSHL_B64";
        let (a, b) = if wide {
            (graph.expr(&[1, 2], "$a | ($b << 32)"), 3)
        } else {
            (1, 2)
        };
        let (result, flag) = graph.calculate(name, a, b, 3, wide).expect(name);
        let root = match output {
            0 => result,
            1 => flag.expect(name),
            2 => graph.expr(&[result], "$a >> 32"),
            _ => panic!("invalid output"),
        };
        let op = j + 3;
        let needed = graph.needed(root);
        let arity = needed.iter().take_while(|&&id| id < BASE).count();
        assert!((1..=3).contains(&arity));
        if name == "S_ADDC_U32" {
            writeln!(needs, "    case {op}: return true;").unwrap();
        }
        if output == 1 {
            writeln!(flags, "    case {op}: return true;").unwrap();
        }
        assert!(needed.iter().copied().take(arity).eq(1..=arity as u32));
        writeln!(c, "    case {op}: return {arity};").unwrap();
        writeln!(body, "    case {op}: {{").unwrap();
        for id in needed.into_iter().filter(|&id| id >= BASE) {
            graph.emit_step(&mut body, id).unwrap();
        }
        writeln!(
            body,
            "        *out = (uint32_t)v{root}; return true;\n    }}"
        )
        .unwrap();
    }
    c.push_str("    default: return 0;\n    }\n}\n\n");
    c.push_str(&flags);
    c.push_str("    default: return false;\n    }\n}\n\n");
    c.push_str(&needs);
    c.push_str("    default: return false;\n    }\n}\n\n");
    c.push_str(&body);
    c.push_str("    default: return false;\n    }\n}\n");
    c
}

#[test]
fn checked_math_emit() {
    let c = generate();
    if let Some(path) = std::env::var_os("CHECKED_MATH_OUT") {
        relift_cache::write_if_changed(&PathBuf::from(path), c.as_bytes()).unwrap();
        return;
    }
    let path = PathBuf::from(env!("CARGO_MANIFEST_DIR"))
        .join("../../../runtime/guests/orbis/ps_math_ops.inc");
    assert_eq!(std::fs::read_to_string(path).unwrap(), c);
}

#[test]
fn checked_math_vectors() {
    let mut c = String::from("#include <stdbool.h>\n#include <stdint.h>\n#include <assert.h>\n");
    c.push_str(&generate());
    c.push_str("int main(void) { uint32_t value;\n");
    let vectors = include_str!(concat!(
        env!("CARGO_MANIFEST_DIR"),
        "/../../../gpus/amdgpu/src/lower/tx/structured/predicate_tests/scalar_vectors.tsv"
    ));
    for (j, &(name, output)) in CheckedSite::MATH_OPS.iter().enumerate() {
        let op = j + 3;
        let mut cases = 0;
        for line in vectors.lines().skip(1) {
            let fields = line.split('\t').collect::<Vec<_>>();
            let [instruction, raw, a, b, old, input, result, flag] = fields[..] else {
                panic!("{line}")
            };
            if instruction != name {
                continue;
            }
            let hex = |s: &str| u64::from_str_radix(s, 16).unwrap();
            let expected = match output {
                0 => hex(result) as u32,
                1 => hex(flag) as u32,
                2 => (hex(result) >> 32) as u32,
                _ => unreachable!(),
            };
            let (a, b, input) = match name {
                "S_ADDK_I32" | "S_MULK_I32" => (hex(old) as u32, hex(raw) as i16 as i32 as u32, 0),
                "S_BITSET0_B32" => (hex(a) as u32, hex(old) as u32, 0),
                "S_LSHL_B64" => (hex(a) as u32, (hex(a) >> 32) as u32, hex(b) as u32),
                _ => (hex(a) as u32, hex(b) as u32, hex(input) as u32),
            };
            writeln!(
                c,
                "assert(math_arity({op}) != 0 && math_carry({op}) == {});",
                u8::from(output == 1)
            )
            .unwrap();
            writeln!(
                c,
                "assert(math_eval({op},{a}u,{b}u,{input}u,&value) && value == {expected}u);"
            )
            .unwrap();
            writeln!(
                c,
                "assert(math_needs_carry({op}) == {});",
                u8::from(name == "S_ADDC_U32")
            )
            .unwrap();
            cases += 1;
        }
        assert!(cases > 0, "missing shader and host vectors for {name}");
    }
    c.push_str("return 0; }\n");
    let Some(cc) = relift_build::find_tool("clang") else {
        relift_build::skip_test("no clang on PATH for checked math vectors");
        return;
    };
    let dir = std::env::temp_dir().join(format!("relift-checked-math-{}", std::process::id()));
    std::fs::create_dir(&dir).unwrap();
    let source = dir.join("math.c");
    let exe = dir.join(format!("math{}", std::env::consts::EXE_SUFFIX));
    relift_cache::write_if_changed(&source, c.as_bytes()).unwrap();
    let status = relift_proc::command(cc)
        .args(["-std=c11", "-Wall", "-Wextra", "-Werror"])
        .arg(&source)
        .arg("-o")
        .arg(&exe)
        .status()
        .unwrap();
    let passed = status.success() && relift_proc::command(&exe).status().unwrap().success();
    std::fs::remove_dir_all(dir).unwrap();
    assert!(passed);
}
