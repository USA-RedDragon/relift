//! The C of RAM instructions packed into one file per run of units
//! (`pack_ram_units`): several opcode keys at one address, as a test
//! driver's slot gives, come out as one file that defines every unit's
//! table and function once and compiles with warnings as errors.

use std::path::PathBuf;

use relift_gb::program::{FIXED, lift};
use relift_gb_formats::synth;

#[test]
fn ram_units_of_one_address_share_a_file_that_compiles() {
    let Some(cc) = relift_build::find_tool("clang") else {
        relift_build::skip_test("no clang on PATH");
        return;
    };
    let rom = synth::rom(&synth::Spec::default());
    let report = relift_gb_analyze::analyze(&rom).expect("the ROM analyzes");
    let ram: Vec<(u16, u16)> = [0x00, 0x3C, 0x3D, 0x04, 0x05]
        .into_iter()
        .map(|k| (0xC000, k))
        .chain([(0xC010, 0x00)])
        .collect();
    let l = lift(&rom, &report, &ram, [0; 32]);
    let ram_units: Vec<_> = l
        .units
        .iter()
        .filter(|u| u.bank != FIXED && u.dir.starts_with("ram"))
        .collect();
    assert_eq!(
        ram_units.len(),
        1,
        "one unit for the RAM slots: one function per pc, picked by opcode key"
    );
    let carriers: Vec<_> = ram_units
        .iter()
        .filter(|u| !u.output.files.is_empty())
        .collect();
    assert_eq!(carriers.len(), 1, "all in one file");
    let files = &carriers[0].output.files;
    let text = &files
        .iter()
        .find(|f| f.name == "shard0000.c")
        .expect("shard0000.c")
        .text;
    for pc in ["c000", "c010"] {
        assert_eq!(
            text.matches(&format!("RL_TEXT RL_LIFTED(gb_ram_{pc}"))
                .count(),
            1,
            "the function of slot {pc}"
        );
    }

    let root = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("gb-ram-pack");
    let _ = std::fs::remove_dir_all(&root);
    std::fs::create_dir_all(&root).expect("the scratch dir is creatable");
    for f in files.iter().filter(|f| f.name.ends_with(".c")) {
        relift_cache::write_if_changed(&root.join(&f.name), f.text.as_bytes())
            .expect("the C file is writable");
    }
    relift_cache::write_if_changed(
        &root.join(relift_emit::PRELUDE_NAME),
        relift_emit::PRELUDE.as_bytes(),
    )
    .expect("the prelude is writable");
    let rt = PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../../../runtime");
    let out = relift_proc::command(&cc)
        .args([
            "-std=c11",
            "-O1",
            "-Werror",
            "-c",
            "shard0000.c",
            "-o",
            "shard.o",
        ])
        .arg("-I")
        .arg(rt.join("core/include"))
        .arg("-I")
        .arg(rt.join("cpus/sm83/include"))
        .arg("-I")
        .arg(rt.join("guests/gb/exact/include"))
        .current_dir(&root)
        .output()
        .expect("clang runs");
    assert!(
        out.status.success(),
        "the RAM shard compiles:\n{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let _ = std::fs::remove_dir_all(&root);
}
