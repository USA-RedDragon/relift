mod tiny;

use relift_switch_formats::{npdm, nso};
use sha2::{Digest, Sha256};

const PROGRAM_ID: u64 = 0x0100_0000_0000_1234;
const IMAGE: &[u8] = include_bytes!("tiny/ldrro.bin");

#[test]
fn loader_fixture_matches_source() {
    if relift_build::find_tool("llvm-mc").is_none()
        || relift_build::find_tool("llvm-objcopy").is_none()
    {
        relift_build::skip_test("no llvm-mc or llvm-objcopy for the loader assembly fixture");
        return;
    }
    let matches = tiny::matches_source("ldrro", IMAGE).expect("loader fixture assembled and read");
    assert!(matches);
}

fn registration(nro: &[u8]) -> Vec<u8> {
    let mut nrr = vec![0; 0x1000];
    nrr[..4].copy_from_slice(b"NRR0");
    nrr[0x330..0x338].copy_from_slice(&PROGRAM_ID.to_le_bytes());
    nrr[0x338..0x33c].copy_from_slice(&0x1000u32.to_le_bytes());
    nrr[0x340..0x344].copy_from_slice(&0x350u32.to_le_bytes());
    nrr[0x344..0x348].copy_from_slice(&1u32.to_le_bytes());
    nrr[0x350..0x370].copy_from_slice(&Sha256::digest(nro));
    nrr
}

#[test]
fn registered_nro_calls_back_through_relocations_after_each_load() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("e2e-ldrro");
    let project = root.join("tiny");
    let exefs = root.join("dump/exefs");
    let romfs = root.join("dump/romfs");
    for dir in [&project, &exefs, &romfs] {
        std::fs::create_dir_all(dir).unwrap();
    }
    let nro = &IMAGE[0x2000..];
    let nrr = registration(nro);
    let main = nso::build(&nso::NsoSpec {
        text: IMAGE[..0x1000].to_vec(),
        rodata: [&IMAGE[0x1000..], &nrr].concat(),
        data: vec![0; 0x1000],
        bss: 0x1000,
        build_id: [0x11; 32],
        dyn_extents: [(0, 5), (0x20, 48)],
        compress: true,
    });
    let svcs = &[1, 7, 0x1f, 0x21, 0x27];
    let meta = npdm::build_with(
        "tiny",
        PROGRAM_ID,
        0x10000,
        &[("ldr:ro", false)],
        Some((svcs, svcs)),
    );
    relift_cache::write_if_changed(&exefs.join("main"), &main).unwrap();
    relift_cache::write_if_changed(&exefs.join("main.npdm"), &meta).unwrap();
    relift_cache::write_if_changed(&romfs.join("module.nro"), nro).unwrap();
    relift_cache::write_if_changed(&romfs.join("module.nrr"), &nrr).unwrap();
    let cache = root.join("cache").display().to_string();
    for args in [
        &["--cache-dir", &cache, "import", "../dump"][..],
        &["--cache-dir", &cache, "-j", "3", "build"],
    ] {
        let out = tiny::relift(&project, args);
        assert!(
            out.status.success(),
            "{args:?}: {}",
            String::from_utf8_lossy(&out.stderr)
        );
    }
    let out = relift_proc::command(root.join("cache/projects/tiny/build/host/tiny"))
        .current_dir(project)
        .output()
        .unwrap();
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{stderr}");
    assert_eq!(
        String::from_utf8_lossy(&out.stdout),
        "unloaded\n",
        "{stderr}"
    );
}
