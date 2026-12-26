use super::*;
use relift_orbis_formats::synth::{self, Spec};

#[test]
fn the_container_selects_the_cpu_and_gpu_together() {
    for ps5 in [false, true] {
        let elf = synth::build(&Spec {
            ps5_tags: !ps5,
            ..Spec::default()
        });
        let bytes = if ps5 {
            synth::ps5_self(&elf, 0, 0)
        } else {
            synth::fake_self(&elf, 0, 0)
        };
        let p = Program::parse(&bytes).unwrap();
        let text = program_c(&p, "sample", None, &segments(&p).unwrap()).unwrap();
        assert!(text.contains(&format!(".gfx10 = {ps5},")), "{text}");
        assert!(text.contains(".kernels = NULL, .kernel_count = 0"));
        assert!(text.contains(".imports = NULL, .import_count = 0"));
    }
}

#[test]
fn the_header_excludes_linux_x64() {
    let mut bytes = synth::build(&Spec::default());
    assert!(recognizes(&bytes));
    bytes[16..18].copy_from_slice(&2u16.to_le_bytes());
    assert!(!recognizes(&bytes));
}
