//! Hand-assembled disc. BS2 calls the apploader, which requests one read
//! into MEM1, then transfers control to the DOL's halt instruction.
#[path = "gc/compressed.rs"]
mod compressed;
mod tiny;
#[path = "gc/wii.rs"]
mod wii;

#[cfg(all(target_os = "linux", target_arch = "x86_64", target_env = "gnu"))]
#[path = "gc/prebuilt.rs"]
mod prebuilt;

fn disc() -> Vec<u8> {
    let mut image = vec![0; 0x5000];
    image[..6].copy_from_slice(b"GZZE00");
    image[32..39].copy_from_slice(b"GC test");
    let mut put = |at: usize, words: &[u32]| {
        for (chunk, word) in image[at..].as_chunks_mut::<4>().0.iter_mut().zip(words) {
            chunk.copy_from_slice(&word.to_be_bytes());
        }
    };
    put(28, &[0xc2339f3d]);
    put(0x420, &[0x4000, 0x4800, 12, 12]);
    put(0x4800, &[0x01000000, 0, 1]);
    put(0x2450, &[0x81200000, 0x60, 0]);
    // Store the init, main and close addresses through r3, r4 and r5.
    put(
        0x2460,
        &[
            0x3cc08120, 0x60c60020, 0x90c30000, 0x38c60004, 0x90c40000, 0x38c6002c, 0x90c50000,
            0x4e800020,
        ],
    );
    put(0x2480, &[0x4e800020]);
    // Request 4 bytes once: the previous length is zero on first call.
    put(
        0x2484,
        &[
            0x80c40000, 0x3ce08000, 0x60e74000, 0x90e30000, 0x38e00004, 0x90e40000, 0x38e04100,
            0x90e50000, 0x38600004, 0x7c661850, 0x4e800020,
        ],
    );
    put(0x24b0, &[0x3c608000, 0x60634000, 0x4e800020]);
    put(0x4000, &[0x100]);
    put(0x4048, &[0x80004000]);
    put(0x4090, &[4]);
    put(0x40e0, &[0x80004000]);
    put(0x4100, &[0x48000000]);
    image
}

#[test]
fn unknown_disc_lists_inputs() {
    let root = tiny::scratch("unknown-disc");
    let image = root.join("other.iso");
    let cache = root.join("xdg-cache");
    let config = root.join("xdg-config");
    let env = [
        ("XDG_CACHE_HOME", cache.to_str().unwrap()),
        ("XDG_CONFIG_HOME", config.to_str().unwrap()),
        ("RELIFT_CACHE_DIR", ""),
    ];
    for magic in [0_u32, 0x5d1c_9ea3] {
        let mut header = [0; 32];
        header[24..28].copy_from_slice(&magic.to_be_bytes());
        relift_cache::write_if_changed(&image, &header).expect("disc");
        let out = tiny::relift_env(&root, &["import", &image.display().to_string()], &env);
        assert!(!out.status.success());
        let log = String::from_utf8_lossy(&out.stderr);
        for name in [
            "GameCube", "ISO", "GCM", "CISO", "GCZ", "RVZ", "WIA", "WBFS", "TGC", "Wii",
        ] {
            assert!(log.contains(name), "{log}");
        }
    }
    std::fs::remove_dir_all(root).expect("cleanup");
}

#[test]
fn disc_boot() {
    let root = tiny::scratch("gc-disc");
    let project = root.join("sample");
    std::fs::create_dir_all(&project).expect("project");
    let image = root.join("test disc.iso");
    relift_cache::write_if_changed(&image, &disc()).expect("disc");
    let cache = root.join("cache").display().to_string();
    let run = |args: &[&str]| {
        let mut cmd = vec!["--cache-dir", &cache, "-j", "4"];
        cmd.extend(args);
        let out = tiny::relift_env(
            &project,
            &cmd,
            &[("RELIFT_VIDEO", "headless"), ("RELIFT_AUDIO", "null")],
        );
        let log = String::from_utf8_lossy(&out.stderr).into_owned();
        assert!(out.status.success(), "{log}");
        log
    };
    run(&["import", &image.display().to_string()]);
    let manifest = std::fs::read_to_string(project.join("relift.toml")).expect("manifest");
    assert!(manifest.contains("guest = \"gc\""), "{manifest}");
    std::fs::remove_file(image).expect("only the imported copy remains");
    run(&["build"]);
    let host = root.join("cache/projects/sample/build/host");
    let exe = host.join(if cfg!(windows) {
        "sample.exe"
    } else {
        "sample"
    });
    let info = tiny::relift(&project, &["info", &exe.display().to_string()]);
    assert!(
        info.status.success(),
        "{}",
        String::from_utf8_lossy(&info.stderr)
    );
    let doc: serde_json::Value = serde_json::from_slice(&info.stdout).expect("program info");
    assert_eq!(doc["identity"]["platform"], "gc");
    assert_eq!(doc["identity"]["title_id"], "GZZE00");
    let shard = host.join("c/dol/shard0000.c");
    std::fs::remove_file(&shard).expect("simulate incomplete cache");
    let log = run(&["run"]);
    assert!(shard.is_file());
    assert!(project.join("save/GZZE00.card.raw").is_file());
    assert!(
        log.contains("apploader completed 1 reads, FST 0, entry 0x80004000"),
        "{log}"
    );
    std::fs::remove_dir_all(root).expect("cleanup");
}
