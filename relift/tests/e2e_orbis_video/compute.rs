use super::{ImportSpec, Spec, synth, tiny};

fn image(lds: bool, change: Option<(usize, u32)>, mutate: bool) -> Vec<u8> {
    let data = 2 * synth::BASE as u32 + 0x4000;
    let shader = data + 0x200;
    let out = data + 0x4000;
    let expected = data + 0x800;
    let mut bytes = vec![0u8; 0x8000];
    let mut put = |offset: usize, words: &[u32]| {
        for (dst, value) in bytes[offset..].as_chunks_mut::<4>().0.iter_mut().zip(words) {
            *dst = value.to_le_bytes();
        }
    };
    let mask = if lds { 1 } else { 0x8000000180000025u64 };
    let tag = 0xabcd0123;
    let mut commands = [
        0xc0037602,
        0x207,
        64,
        1,
        1,
        0xc0027602,
        0x20c,
        shader >> 8,
        0,
        0xc0027602,
        0x212,
        0x30041,
        if lds { 0x800e } else { 14 },
        0xc0077602,
        0x240,
        out,
        16 << 16,
        64,
        0x77fac,
        mask as u32,
        (mask >> 32) as u32,
        tag,
        0xc0031502,
        1,
        1,
        1,
        1,
    ];
    if let Some((index, value)) = change {
        commands[index] = value;
    }
    put(0, &[data + 0x80, 0, (commands.len() * 4) as u32]);
    put(0x80, &commands);
    if lds {
        put(
            0x200,
            &[
                0x7e020206, 0xbe88047e, 0xbefe0404, 0xbefc03ff, 512, 0xd83401fc, 0x100, 0xbf8c0000,
                0xbefe0408, 0xbefc03ff, 0x201fc, 0x7e0402fe, 0x7e060300, 0x7e080206, 0x7e0a02fe,
                0xe0782000, 0x80000200, 0xbf8c0000, 0xbf810000,
            ],
        );
        for lane in 0..64 {
            put(0x800 + 16 * lane as usize, &[tag, lane, tag, tag]);
        }
    } else {
        put(
            0x200,
            &[
                0x7e020206, 0x7e040300, 0xbeea0404, 0x00060300, 0x7e08026a, 0x7e0a026b, 0xe0782000,
                0x80000200, 0xbf8c0000, 0xbf810000,
            ],
        );
        for lane in 0..64 {
            let value = if mask >> lane & 1 == 0 { lane } else { tag };
            put(
                0x800 + 16 * lane as usize,
                &[lane, value, mask as u32, (mask >> 32) as u32],
            );
        }
    }
    bytes[0x4000..0x4400].fill(0x5a);
    let call = |code: &mut Vec<u8>, i: u32| {
        code.extend([0xff, 0x15]);
        code.extend((0xc000 + i * 8 - code.len() as u32 - 4).to_le_bytes());
    };
    let mut code = vec![0x53];
    if mutate {
        code.extend([0xc6, 4, 0x25]);
        code.extend(shader.to_le_bytes());
        code.push(5);
    }
    code.extend([0xbf, 1, 0, 0, 0, 0xbe]);
    code.extend(data.to_le_bytes());
    code.push(0xba);
    code.extend((data + 8).to_le_bytes());
    code.extend([0x31, 0xc9, 0x45, 0x31, 0xc0]);
    call(&mut code, 0);
    code.extend([0x89, 0xc7, 0xbe]);
    code.extend(out.to_le_bytes());
    code.push(0xba);
    code.extend(expected.to_le_bytes());
    code.extend([0x31, 0xc9]);
    let loop_pc = code.len();
    code.extend([
        0x8b, 0x04, 0x8e, 0x33, 0x04, 0x8a, 0x09, 0xc7, 0xff, 0xc1, 0x81, 0xf9, 0, 1, 0, 0, 0x75,
    ]);
    code.push((loop_pc as isize - code.len() as isize - 1) as u8);
    code.extend([
        0x85, 0xff, 0x40, 0x0f, 0x95, 0xc7, 0x40, 0x0f, 0xb6, 0xff, 0x83, 0xc7, 42,
    ]);
    call(&mut code, 1);
    code.extend([0x5b, 0xc3]);
    let import = |lib: &str, id, name: &str| ImportSpec {
        library: lib.into(),
        library_id: id,
        module: lib.into(),
        module_id: id,
        funcs: vec![name.into()],
    };
    synth::build_split(
        &Spec {
            code,
            imports: vec![
                import("libSceGnmDriver", 1, "sceGnmSubmitCommandBuffers"),
                import("libkernel", 2, "_exit"),
            ],
            ..Spec::default()
        },
        &bytes,
    )
}

fn run(name: &str, mode: &str, change: Option<(usize, u32)>, mutate: bool, stop: Option<&str>) {
    run_shader(name, mode, false, change, mutate, stop);
}

fn run_shader(
    name: &str,
    mode: &str,
    lds: bool,
    change: Option<(usize, u32)>,
    mutate: bool,
    stop: Option<&str>,
) {
    let root = tiny::scratch(name);
    let project = root.join("game");
    std::fs::create_dir_all(&project).unwrap();
    let input = root.join("eboot.bin");
    relift_cache::write_if_changed(&input, &image(lds, change, mutate)).unwrap();
    let cache = root.join("cache");
    for args in [
        vec!["import", input.to_str().unwrap()],
        vec!["build", "--dev", "--emit.exec", mode],
    ] {
        let mut cmd = vec!["--cache-dir", cache.to_str().unwrap(), "-j", "4"];
        cmd.extend(args);
        let built = tiny::relift_env(
            &project,
            &cmd,
            &[
                ("RELIFT_TEST_SEED", "off"),
                (
                    "RELIFT_ORBIS_WHOLE",
                    if mode == "native" { "1" } else { "0" },
                ),
            ],
        );
        assert!(built.status.success(), "{built:?}");
    }
    let out = relift_proc::command(cache.join("projects/game/build/host/game"))
        .current_dir(&project)
        .env("XDG_DATA_HOME", &root)
        .env("RELIFT_VIDEO", "offscreen")
        .output()
        .unwrap();
    let log = String::from_utf8_lossy(&out.stderr);
    if mode == "native"
        && out.status.code() == Some(70)
        && (log.contains("native-x64-feature") || log.contains("native-x64-profile:"))
    {
        relift_build::skip_test(&format!("native PS4 host requirements: {log}"));
    } else if let Some(reason) = stop {
        assert!(!out.status.success() && log.contains(reason), "{out:?}");
    } else {
        assert_eq!(out.status.code(), Some(42), "{out:?}");
    }
    std::fs::remove_dir_all(root).unwrap();
}

#[test]
fn ps4_compute_lifted() {
    run("ps4-cs-lifted", "lifted", None, false, None);
}

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
#[test]
fn ps4_compute_native() {
    run("ps4-cs-native", "native", None, false, None);
}

#[test]
fn ps4_compute_stops() {
    for (name, index, value, reason) in [
        ("ps4-cs-trap", 12, 14 | 64, "COMPUTE_PGM_RSRC2.TRAP_PRESENT"),
        ("ps4-cs-excp", 12, 14 | 1 << 24, "COMPUTE_PGM_RSRC2.EXCP_EN"),
        ("ps4-cs-mode", 11, 0x41, "COMPUTE_PGM_RSRC1/2"),
        ("ps4-cs-threads", 2, 32, "COMPUTE_NUM_THREAD"),
        ("ps4-cs-size", 17, 63, "CI compute output descriptor"),
        ("ps4-cs-grid", 23, 2, "CI DISPATCH_DIRECT grid"),
    ] {
        run(name, "lifted", Some((index, value)), false, Some(reason));
    }
    run(
        "ps4-cs-code",
        "lifted",
        None,
        true,
        Some("CI compute shader mismatch"),
    );
}
#[test]
fn ps4_compute_lds() {
    run_shader("ps4-lds", "lifted", true, None, false, None);
    for (name, r2) in [("ps4-lds-none", 14), ("ps4-lds-large", 0x1000e)] {
        run_shader(
            name,
            "lifted",
            true,
            Some((12, r2)),
            false,
            Some("COMPUTE_PGM_RSRC2.LDS_SIZE"),
        );
    }
}
#[test]
fn ps4_compute_lds_faults() {
    for (name, mask, reason) in [
        ("ps4-lds-uninit", 0, "uninitialized LDS"),
        ("ps4-lds-bounds", 2, "LDS bounds or alignment"),
    ] {
        run_shader(name, "lifted", true, Some((19, mask)), false, Some(reason));
    }
}
