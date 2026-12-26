mod tiny;

use relift_orbis_formats::synth::{self, Spec};

#[test]
fn indirect_stops_name_the_function_containing_the_target() {
    let root = tiny::scratch("orbis-span");
    let cache = root.join("cache");
    for ps5 in [false, true] {
        let project = root.join(if ps5 { "ps5" } else { "ps4" });
        std::fs::create_dir_all(&project).unwrap();
        let input = project.join("program.elf");
        let code = vec![
            0x48, 0x8d, 0x05, 0xf9, 0xff, 0xff, 0xff, 0x8b, 0x17, 0x48, 0x01, 0xd0, 0xff, 0xd0,
            0xc3,
        ];
        relift_cache::write_if_changed(
            &input,
            &synth::build(&Spec {
                code,
                ps5_tags: ps5,
                ..Spec::default()
            }),
        )
        .unwrap();
        let common = ["--cache-dir", cache.to_str().unwrap(), "-j", "2"];
        let mut args = common.to_vec();
        args.extend(["import", input.to_str().unwrap()]);
        let imported = tiny::relift(&project, &args);
        assert!(imported.status.success(), "{imported:?}");
        let mut args = common.to_vec();
        args.push("run");
        let stopped = tiny::relift(&project, &args);
        assert!(!stopped.status.success(), "{stopped:?}");
        let output = format!(
            "{}{}",
            String::from_utf8_lossy(&stopped.stdout),
            String::from_utf8_lossy(&stopped.stderr)
        );
        assert!(output.contains("orbis-unlifted"), "{output}");
        assert!(output.contains("in entry+0x1"), "{output}");
    }
    std::fs::remove_dir_all(root).unwrap();
}
