mod tiny;

use relift_orbis_formats::synth::{self, ImportSpec, Spec};

#[test]
fn lifted_programs_exit_through_the_kernel() {
    let root = tiny::scratch("orbis");
    let cache = root.join("cache");
    for (ps5, status) in [(false, 24), (true, 25)] {
        let project = root.join(format!("program{status}"));
        std::fs::create_dir_all(&project).unwrap();
        let input = root.join("eboot.bin");
        let bytes = synth::build(&Spec {
            code: vec![
                0xbf, status, 0, 0, 0, 0xff, 0x15, 5, 0, 0, 0, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc,
            ],
            imports: vec![ImportSpec {
                library: "libkernel".into(),
                library_id: 1,
                module: "libkernel".into(),
                module_id: 1,
                funcs: vec!["_exit".into()],
            }],
            ps5_tags: ps5,
            ..Spec::default()
        });
        relift_cache::write_if_changed(&input, &bytes).unwrap();
        for (args, want) in [
            (vec!["import", input.to_str().unwrap()], 0),
            (vec!["build"], 0),
            (vec!["run"], i32::from(status)),
        ] {
            let mut cmd = vec!["--cache-dir", cache.to_str().unwrap(), "-j", "4"];
            cmd.extend(args);
            let out = tiny::relift(&project, &cmd);
            assert_eq!(
                out.status.code(),
                Some(want),
                "{cmd:?}: {}{}",
                String::from_utf8_lossy(&out.stdout),
                String::from_utf8_lossy(&out.stderr)
            );
            let text = std::fs::read_to_string(project.join("relift.toml")).unwrap();
            assert!(text.contains("guest = \"orbis\""), "{text}");
        }
    }
    std::fs::remove_dir_all(root).unwrap();
}
