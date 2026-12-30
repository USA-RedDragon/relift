use super::*;
use relift_gpu_amdgpu::{Decode, Isa};
use std::fs;

fn state() -> State {
    let mut state = State([Source::default(); 108], true);
    for (r, source) in state.0.iter_mut().take(6).enumerate() {
        source.id = r as u32 + 1;
    }
    state
}

#[test]
fn uniform_masks_only() {
    for (mov, branch) in [(0xbeea0400, 0xbf860003), (0xbefe0400, 0xbf880003)] {
        let mut words = [mov, branch, 0xf4200200, 0xfa000000, 0xbf8cc07f, 0xbf810000];
        let trace = |words: &[u32]| {
            super::super::prove_images(&Isa::Ps5.decode_all(words).unwrap(), 6, true)
        };
        let plan = trace(&words).unwrap();
        assert!(!plan.loads[0].guard.equal);
        words[1] += 1 << 16;
        assert!(trace(&words).unwrap().loads[0].guard.equal);
        words[0] = 0x7d840802;
        assert!(trace(&words).is_err());
    }
}

#[test]
fn pending_or_lane_words_never_supply_a_guard() {
    let cmp = Isa::Ps5.decode_all(&[0xbf120200]).unwrap()[0];
    let mut graph = Graph::default();
    let mut regs = state();
    let mut guard = None;
    regs.0[1].pending = true;
    assert!(graph.step(&cmp, &mut regs, &mut guard, false).is_err());
    regs.0[1] = Source {
        lane_mask: true,
        ..Source::default()
    };
    assert!(graph.step(&cmp, &mut regs, &mut guard, false).unwrap());
    assert!(guard.is_none());
    let odd = Isa::Ps5.decode_all(&[0xbf120201]).unwrap()[0];
    assert!(graph.step(&odd, &mut regs, &mut guard, false).is_err());
}

#[test]
fn compiled_scalar_vectors() {
    let mut code = String::from("#include <stdbool.h>\n#include <stdint.h>\n#include <stdio.h>\n");
    let mut calls = String::from("int main(void) { uint32_t out;\n");
    let mut shifted = super::super::super::pixel_tests::shifted::shifted_buffer_mrt(5);
    shifted.insert(2, 0xbea40381);
    shifted[3] = 0x8f6a8524;
    let decoded = Isa::Ps5.decode_all(&shifted).unwrap();
    let plan = super::super::prove_images(&decoded, 6, true).unwrap();
    let load = &plan.loads[2];
    assert_eq!(
        (load.root, load.byte_offset, load.words, load.shift),
        (37, 0, 8, 0)
    );
    assert!(load.buffer && load.index >= BASE);
    plan.scalar.emit(&mut code, usize::MAX).unwrap();
    writeln!(
        calls,
        "if (!pixel_eval{}({}u, NULL, NULL, &out) || out != 32u) return 2;",
        usize::MAX,
        load.index
    )
    .unwrap();
    let hex = |s: &str| u64::from_str_radix(s, 16).unwrap();
    for (row, line) in include_str!(concat!(
        env!("CARGO_MANIFEST_DIR"),
        "/../../../gpus/amdgpu/src/lower/tx/structured/predicate_tests/scalar_vectors.tsv"
    ))
    .lines()
    .skip(1)
    .enumerate()
    {
        let fields: Vec<_> = line.split('\t').collect();
        let [name, raw, a, b, old, carry, result, flag] = fields[..] else {
            panic!("{line}")
        };
        let i = Isa::Ps5.decode_all(&[hex(raw) as u32]).unwrap()[0];
        assert_eq!(i.name(), name);
        let mut graph = Graph::default();
        let mut regs = state();
        let mut condition = Some(Guard {
            source: graph.literal(hex(carry)),
            equal: true,
            value: 1,
        });
        assert!(
            graph.step(&i, &mut regs, &mut condition, false).unwrap(),
            "{name}"
        );
        let mut checks = vec![(condition.expect(name).source, hex(flag) as u32)];
        if result != "-" {
            checks.push((regs.0[4].id, hex(result) as u32));
            if is_pair(&i, "SDST") {
                checks.push((regs.0[5].id, (hex(result) >> 32) as u32));
            }
        }
        let data = [a, b, old]
            .map(hex)
            .into_iter()
            .flat_map(|n| [n as u32, (n >> 32) as u32])
            .map(|word| format!("{word}u"))
            .collect::<Vec<_>>()
            .join(", ");
        writeln!(calls, "{{ const uint32_t data[] = {{ {data} }};").unwrap();
        for (id, expected) in checks {
            assert_ne!(id, 0, "{name}");
            let id = graph.expr(&[id], "$a");
            graph.require(id);
            writeln!(calls, "if (!pixel_eval{row}({id}u, data, read_word, &out) || out != {expected}u) {{ puts(\"{name} row {row} expected {expected}\"); return 1; }}").unwrap();
        }
        writeln!(calls, "}}").unwrap();
        graph.emit(&mut code, row).unwrap();
    }
    code.push_str("static bool read_word(const void *p, uint32_t id, uint32_t *out) { if (!id || id > 6) return false; *out = ((const uint32_t *)p)[id-1]; return true; }\n");
    code.push_str(&calls);
    code.push_str("return 0; }\n");
    let dir = std::env::temp_dir().join(format!("relift-scalar-{}", std::process::id()));
    fs::create_dir(&dir).unwrap();
    let source = dir.join("scalar.c");
    let exe = dir.join("scalar");
    relift_cache::write_if_changed(&source, code.as_bytes()).unwrap();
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
        .then(|| relift_proc::command(&exe).output().unwrap());
    fs::remove_dir_all(dir).unwrap();
    assert!(
        build.status.success(),
        "{}",
        String::from_utf8_lossy(&build.stderr)
    );
    let run = run.unwrap();
    assert!(
        run.status.success(),
        "{}",
        String::from_utf8_lossy(&run.stdout)
    );
}
