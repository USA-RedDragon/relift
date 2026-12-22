use std::path::Path;

#[test]
fn data_with_an_empty_unit_compiles_for_wasm32() {
    let Some(zig) = relift_build::find_tool("zig") else {
        relift_build::skip_test("no zig on PATH");
        return;
    };
    let build =
        Path::new(env!("CARGO_TARGET_TMPDIR")).join(format!("nds-data-{}", std::process::id()));
    let c = build.join("c");
    std::fs::create_dir_all(&c).expect("the build directory is creatable");
    let rom = [1, 2, 3];
    let bytes = [4, 5, 6];
    let blobs: [&[u8]; 2] = [&bytes, &[]];
    relift_cache::write_if_changed(&c.join("rom.bin"), &rom).expect("the ROM writes");
    for (k, blob) in blobs.iter().enumerate() {
        relift_cache::write_if_changed(&c.join(relift_nds::program::blob_file(k)), blob)
            .expect("the unit blob writes");
    }
    let data = relift_nds::program::data_c(&rom, &blobs);
    relift_cache::write_if_changed(&c.join("data.c"), data.as_bytes()).expect("data.c writes");
    let out = relift_proc::command(zig)
        .current_dir(&build)
        .args([
            "cc",
            "-target",
            "wasm32-freestanding",
            "-ffreestanding",
            "-std=c11",
            "-I.",
            "-c",
            "c/data.c",
            "-o",
            "data.o",
        ])
        .output()
        .expect("zig cc runs");
    let object = std::fs::read(build.join("data.o"));
    std::fs::remove_dir_all(&build).expect("the build directory is removable");
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    assert!(object.expect("the object reads").starts_with(b"\0asm"));
}
