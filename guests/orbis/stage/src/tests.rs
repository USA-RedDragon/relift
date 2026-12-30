use super::*;
use relift_orbis_formats::synth::{self, Spec};

#[test]
fn orbis_selects_the_shared_atrac9_decoder_only_for_runtime_code() {
    assert!(LAYERS.dirs.contains(&"third_party/libatrac9/src"));
    assert!(LAYERS.files.contains(&"host/atrac9_lib.c"));
    for release in [false, true] {
        let enabled = |flags: Vec<String>| flags.iter().any(|flag| flag == "-DRL_HOST_ATRAC9");
        assert!(enabled((LAYERS.rt_defines)(release)));
        assert!(!enabled((LAYERS.lifted_defines)(release)));
        assert!(!enabled((Layers::BASE.rt_defines)(release)));
    }
}

#[test]
fn cosine_runtime_keeps_each_supported_source_list() {
    let standard = LAYERS.files;
    let native_windows = [ATRAC9_SOURCE, CLOSED_WINDOWS_SOURCE];
    for list in [standard, native_windows.as_slice()] {
        let with_cos = cos_runtime_files(list).unwrap();
        assert_eq!(&with_cos[..list.len()], list);
        assert_eq!(&with_cos[list.len()..], &[COS_DECODER]);
    }
    assert!(cos_runtime_files(&[ATRAC9_SOURCE, "extra.c"]).is_err());
    assert!(cos_runtime_files(&[CLOSED_WINDOWS_SOURCE]).is_err());
}

#[test]
fn linked_image_status_names_the_console() {
    assert_eq!(linked_image_status(false), "using linked PS4 image");
    assert_eq!(linked_image_status(true), "using linked PS5 image");
}

#[test]
fn download_mount_emits_only_valid_effective_ps5_metadata() {
    let app = std::env::temp_dir().join(format!("relift-orbis-download-{}", std::process::id()));
    let sys = app.join("sce_sys");
    std::fs::create_dir_all(&sys).unwrap();
    let p = Program::parse(&synth::ps5_self(&synth::build(&Spec::default()), 0, 0)).unwrap();
    let emit = |ps5: bool| {
        let launch = Launch::snapshot(ps5, "sample".into(), Some(&app)).unwrap();
        program_c(
            &[&p],
            (&shaders::Shaders::default(), &tls::Tls::default()),
            &launch,
            (&segments(&p).unwrap(), &modules::DataBindings::default()),
            &[],
            (&["orbis".into()], false),
        )
        .unwrap()
    };
    let param = sys.join("param.json");
    let target = sys.join("target-param.json");
    let origin = sys.join("origin-param.json");
    write_if_changed(&origin, br#"{"titleId":"TEST00002","downloadDataSize":8}"#).unwrap();
    assert!(!emit(true).contains("rl_orbis_download_mount_configure("));
    write_if_changed(&param, br#"{"titleId":"TEST00001"}"#).unwrap();
    assert!(emit(true).contains("rl_orbis_download_mount_configure(\"TEST00001\", 0ull)"));
    for size in [1_u64, 4_194_305, u64::MAX / 1024, u64::MAX] {
        let json = format!(r#"{{"titleId":"TEST00001","downloadDataSize":{size}}}"#);
        write_if_changed(&param, json.as_bytes()).unwrap();
        assert!(emit(true).contains(&format!(
            "rl_orbis_download_mount_configure(\"TEST00001\", {size}ull)"
        )));
    }
    write_if_changed(&param, br#"{"titleId":"TEST00001","downloadDataSize":7}"#).unwrap();
    assert!(emit(true).contains("rl_orbis_download_mount_configure(\"TEST00001\", 7ull)"));
    write_if_changed(&target, br#"{"titleId":"TEST00003","downloadDataSize":9}"#).unwrap();
    let generated = emit(true);
    let (before_run, _) = generated
        .split_once("rl_orbis_run_with_companions(&program,")
        .unwrap();
    assert!(before_run.contains("rl_orbis_download_mount_configure(\"TEST00003\", 9ull)"));
    assert!(!emit(false).contains("rl_orbis_download_mount_configure("));
    write_if_changed(&target, br#"{"titleId":"TEST00003","downloadDataSize":0}"#).unwrap();
    assert!(emit(true).contains("rl_orbis_download_mount_configure(\"TEST00003\", 0ull)"));
    for bytes in [
        br#"{"titleId":"../bad","downloadDataSize":9}"#.as_slice(),
        br#"{"downloadDataSize":9}"#,
        br#"{"titleId":"TEST00003","downloadDataSize":"9"}"#,
    ] {
        write_if_changed(&target, bytes).unwrap();
        assert!(!emit(true).contains("rl_orbis_download_mount_configure("));
    }
    write_if_changed(&target, br#"{"kernel":{"flexibleMemorySize":8}}"#).unwrap();
    let error = Launch::snapshot(true, "sample".into(), Some(&app))
        .err()
        .unwrap();
    assert!(
        error
            .to_string()
            .contains("ambiguous PS5 package memory parameters")
    );
    std::fs::remove_dir_all(app).unwrap();
}

#[test]
fn ps5_program_c_distinguishes_empty_and_nonempty_tls_headers() {
    use relift_orbis_formats::elf::Segment as ElfSegment;

    let bytes = synth::ps5_self(&synth::build(&Spec::default()), 0, 0);
    let empty = ElfSegment {
        kind: elf::PT_TLS,
        flags: 4,
        offset: 0,
        vaddr: 0,
        filesz: 0,
        memsz: 0,
        align: 0,
    };
    let launch = Launch::snapshot(true, "sample".into(), None).unwrap();
    for needs_tls in [false, true] {
        let mut main = Program::parse(&bytes).unwrap();
        let mut other = Program::parse_at(&bytes, 0x1000_0000).unwrap();
        for image in [&mut main, &mut other] {
            let load = image.elf.segment(elf::PT_LOAD).unwrap();
            image.elf.segments.push(if needs_tls {
                ElfSegment {
                    offset: load.offset,
                    vaddr: load.vaddr,
                    filesz: 8,
                    memsz: 16,
                    align: 16,
                    ..empty
                }
            } else {
                empty
            });
        }
        let tls = tls::Tls::layout(&mut main, std::slice::from_mut(&mut other)).unwrap();
        let mut mapped = segments(&main).unwrap();
        mapped.extend(segments(&other).unwrap());
        let text = program_c(
            &[&main, &other],
            (&shaders::Shaders::default(), &tls),
            &launch,
            (&mapped, &modules::DataBindings::default()),
            &[],
            (&["orbis".into()], false),
        )
        .unwrap();
        assert!(text.contains(&format!(".needs_tls = {needs_tls}")));
        assert_eq!(text.contains(".tls_templates = tls_templates"), needs_tls);
        assert!(text.contains(if needs_tls {
            ".tls_module_id = 2"
        } else {
            ".tls_module_id = 0"
        }));
    }
}

#[test]
fn required_ps5_companion_files_must_be_available_before_startup() {
    use relift_orbis_formats::elf::ET_SCE_DYNAMIC;
    use relift_orbis_formats::fself::PROP_ENCRYPTED;
    use relift_orbis_formats::synth::{ExportSpec, ImportSpec};

    let app = std::env::temp_dir().join(format!("orbis-required-{}", std::process::id()));
    let dir = app.join("sce_module");
    std::fs::create_dir_all(&dir).unwrap();
    let import = |module: &str| ImportSpec {
        library: "api".into(),
        library_id: 7,
        module: module.into(),
        module_id: 9,
        funcs: vec!["sample".into()],
    };
    let mut main = Program::parse(&synth::build(&Spec {
        ps5_tags: true,
        imports: vec![import("consumer")],
        ..Spec::default()
    }))
    .unwrap();
    for name in ["consumer", "provider", "unavailable"] {
        let mut spec = Spec {
            ps5_tags: true,
            e_type: ET_SCE_DYNAMIC,
            module: (name.into(), 1),
            exports: vec![ExportSpec {
                library: "api".into(),
                library_id: 3,
                funcs: vec![("sample".into(), 0)],
            }],
            ..Spec::default()
        };
        if name == "consumer" {
            spec.imports.push(import("provider"));
        }
        let raw = synth::build(&spec);
        let bytes = if name == "unavailable" {
            synth::ps5_self(&raw, 0, PROP_ENCRYPTED)
        } else {
            raw
        };
        write_if_changed(&dir.join(format!("{name}.sprx")), &bytes).unwrap();
    }
    let (mut libs, unavailable) = modules::load(&main, &app).unwrap();
    std::fs::remove_dir_all(app).unwrap();
    assert_eq!(libs.len(), 2);
    assert_eq!(unavailable.len(), 1);
    let main_slot = main.imports[0].slot;
    let consumer_slot = libs[0].imports[0].slot;
    modules::bind(&mut main, &mut libs).unwrap();
    assert_eq!(ps5_slot(&main, main_slot), libs[0].entry());
    assert_eq!(ps5_slot(&libs[0], consumer_slot), libs[1].entry());
    let emit = |main: &Program, libs: &[Program]| {
        let mut c = String::new();
        let programs = [main, &libs[0], &libs[1]];
        companions::emit(&mut c, &programs, &unavailable, &tls::Tls::default()).map(|_| c)
    };
    let text = emit(&main, &libs).unwrap();
    assert_eq!(text.matches(".startup = true").count(), 2);
    assert!(!text.contains("unavailable.sprx"));
    main.elf.dynamic.as_mut().unwrap().needed = vec!["unavailable.sprx".into()];
    let missing = "required PS5 companion 1 is encrypted";
    assert!(
        matches!(emit(&main, &libs), Err(e) if e.to_string() == missing),
        "required encrypted companion reached the runner"
    );
    main.elf.dynamic.as_mut().unwrap().needed.clear();
    libs[1].elf.dynamic.as_mut().unwrap().needed = vec!["/app0/sce_module/unavailable.sprx".into()];
    assert_eq!(emit(&main, &libs).unwrap_err().to_string(), missing);
    libs[1].elf.dynamic.as_mut().unwrap().needed = vec!["/app0/sce_module/missing.sprx".into()];
    assert_eq!(
        emit(&main, &libs).unwrap_err().to_string(),
        "unresolved required PS5 sce_module path"
    );
}

#[test]
fn ps5_program_c_records_staged_companion_dependencies() {
    use relift_orbis_formats::elf::ModuleRef;

    let mut main = Program::parse(&synth::ps5_self(&synth::build(&Spec::default()), 0, 0)).unwrap();
    let mut first = main.clone();
    let mut second = main.clone();
    let named = |name: &str| ModuleRef {
        name: name.into(),
        id: 1,
        major: 1,
        minor: 0,
    };
    main.elf.dynamic.as_mut().unwrap().needed_modules = vec![named("libSceNpCppWebApi")];
    first.base += 0x1000_0000;
    first.bias += 0x1000_0000;
    first.elf.entry = 0;
    let d = first.elf.dynamic.as_mut().unwrap();
    d.module = Some(named("libSceNpCppWebApi"));
    d.needed_modules = vec![named("libFixtureDependency")];
    d.init = Some(main.elf.entry);
    second.base += 0x2000_0000;
    second.bias += 0x2000_0000;
    second.elf.entry = 0;
    let d = second.elf.dynamic.as_mut().unwrap();
    d.module = Some(named("libFixtureDependency"));
    d.needed_modules.clear();
    let segs: Vec<_> = [&main, &first, &second]
        .into_iter()
        .flat_map(|p| segments(p).unwrap())
        .collect();
    let text = program_c(
        &[&main, &first, &second],
        (&shaders::Shaders::default(), &tls::Tls::default()),
        &Launch::snapshot(true, "sample".into(), None).unwrap(),
        (&segs, &modules::DataBindings::default()),
        &[],
        (&["orbis".into()], false),
    )
    .unwrap();
    assert!(text.contains("static const size_t companion_deps_0[] = { 1, }"));
    assert!(text.contains(".sysmodule_id = 0x115u"));
    assert_eq!(text.matches(".startup = true").count(), 2);
    assert!(text.contains("rl_orbis_run_with_companions(&program, orbis_companions, 2)"));

    second
        .elf
        .dynamic
        .as_mut()
        .unwrap()
        .module
        .as_mut()
        .unwrap()
        .minor = 1;
    let mut c = String::new();
    let err =
        companions::emit(&mut c, &[&main, &first, &second], &[], &tls::Tls::default()).unwrap_err();
    assert!(err.to_string().contains("ambiguous or incompatible"));
    main.elf.dynamic.as_mut().unwrap().needed_modules.clear();
    companions::emit(&mut c, &[&main, &first, &second], &[], &tls::Tls::default()).unwrap();
    assert!(c.contains("static const size_t companion_deps_0[] = { SIZE_MAX, }"));

    let d = first.elf.dynamic.as_mut().unwrap();
    d.init_array = Some((0, 8));
    d.needed = vec!["synthetic-unreadable.sprx".into()];
    let mut c = String::new();
    companions::emit(
        &mut c,
        &[&main, &first],
        &["synthetic-unreadable.sprx".into()],
        &tls::Tls::default(),
    )
    .unwrap();
    assert!(c.contains("static const size_t companion_deps_0[] = { 1, }"));
    assert!(c.contains(".unavailable = \"encrypted\""));
    assert!(!c.contains("synthetic-unreadable.sprx"));
    assert!(c.contains(&format!(".init_array = {{{:#x}ull, 8ull}}", first.bias)));
}

#[test]
fn companion_tls_layout_keeps_an_empty_header_slot_before_an_installed_template() {
    let bytes = synth::build(&Spec::default());
    let mut main = Program::parse(&bytes).unwrap();
    let mut empty = Program::parse_at(&bytes, 0x1000_0000).unwrap();
    let mut nonempty = Program::parse_at(&bytes, 0x2000_0000).unwrap();
    let (offset, vaddr) = {
        let load = nonempty.elf.segment(elf::PT_LOAD).unwrap();
        (load.offset, load.vaddr)
    };
    empty.elf.segments.push(elf::Segment {
        kind: elf::PT_TLS,
        flags: 4,
        offset: 0,
        vaddr: 0,
        filesz: 0,
        memsz: 0,
        align: 0,
    });
    nonempty.elf.segments.push(elf::Segment {
        kind: elf::PT_TLS,
        flags: 4,
        offset,
        vaddr,
        filesz: 1,
        memsz: 32,
        align: 32,
    });
    let mut modules = [empty, nonempty];
    let tls = tls::Tls::layout(&mut main, &mut modules).unwrap();
    assert_eq!(tls.module_id(0), 0);
    assert_eq!(tls.module_id(1), 0);
    assert_eq!(tls.module_id(2), 3);
    let mut c = String::new();
    tls.declarations(&mut c).unwrap();
    tls.initializer(&mut c).unwrap();
    assert_eq!(c.matches("{ 0x0ull, 0ull, 0ull, 0ull }").count(), 2);
    assert!(c.contains(".tls_count = 3, .tls_extent = 32ull, .tls_max_align = 32ull"));
    companions::emit(&mut c, &[&main, &modules[0], &modules[1]], &[], &tls).unwrap();
    assert!(c.contains(".needs_tls = false, .tls_module_id = 0"));
    assert!(c.contains(".needs_tls = true, .tls_module_id = 3"));
}

#[test]
fn completed_c_with_the_old_guard_layout_is_not_reused() {
    struct Legacy;
    impl relift_emit::Store for Legacy {
        fn key(&self, _: &[u8]) -> relift_emit::Key {
            [0; 32]
        }

        fn get(&self, _: &relift_emit::Key) -> Option<Vec<u8>> {
            None
        }

        fn keep(&self, _: u64, _: &relift_emit::Key, _: Vec<u8>, _: bool) {}
    }

    let out = std::env::temp_dir().join(format!("orbis-guard-layout-{}", std::process::id()));
    std::fs::create_dir_all(&out).unwrap();
    let p = Program::parse(&synth::build(&Spec {
        code: vec![0x48, 0x01, 0x17, 0xc3],
        ..Spec::default()
    }))
    .unwrap();
    let found = relift_orbis::discover(&p);
    let indexed = found.emit_key(&p, false, "test", "orbis");
    assert!(indexed.contains(", indexed_guards: true"));
    let legacy = indexed.replace(", indexed_guards: true", "");
    let old = emission::complete(
        &out,
        Some(legacy),
        |sink| {
            assert_eq!(found.emit_c(&p, false, Some(&Legacy), sink), 0);
        },
        |_| {},
    )
    .unwrap();
    assert!(!old.reused);
    let shard = out.join("shard0000.c");
    assert!(
        !std::fs::read_to_string(&shard)
            .unwrap()
            .contains("rl_guard_sites")
    );
    let fresh = emission::complete(
        &out,
        Some(indexed),
        |sink| {
            assert_eq!(found.emit_c(&p, false, None, sink), 0);
        },
        |_| {},
    )
    .unwrap();
    assert!(!fresh.reused);
    assert!(
        std::fs::read_to_string(&shard)
            .unwrap()
            .contains("rl_guard_sites")
    );
    std::fs::remove_dir_all(out).unwrap();
}

#[test]
fn a_held_output_lock_reports_before_waiting() {
    use std::sync::mpsc;
    use std::time::Duration;

    let out = std::env::temp_dir().join(format!("orbis-build-lock-{}", std::process::id()));
    std::fs::create_dir_all(&out).unwrap();
    let held = acquire_build_lock(&out, |_| panic!("uncontended lock reported a wait")).unwrap();
    let (notify, events) = mpsc::channel();
    let (done, ready) = mpsc::channel();
    let path = out.clone();
    let worker = std::thread::spawn(move || {
        let lock = acquire_build_lock(&path, |message| notify.send(message).unwrap()).unwrap();
        done.send(()).unwrap();
        drop(lock);
    });
    let waiting = events.recv_timeout(Duration::from_secs(3));
    let premature = ready.try_recv().is_ok();
    drop(held);
    let resumed = premature || ready.recv_timeout(Duration::from_secs(3)).is_ok();
    worker.join().unwrap();
    std::fs::remove_dir_all(&out).unwrap();
    assert_eq!(
        waiting.unwrap(),
        format!(
            "another build is using {}; waiting for it to finish",
            out.display()
        )
    );
    assert!(!premature);
    assert!(resumed);
    assert!(events.try_recv().is_err());
}

#[test]
fn completed_c_units_do_not_enter_the_emitter() {
    let out = std::env::temp_dir().join(format!("orbis-emit-unit-{}", std::process::id()));
    std::fs::create_dir_all(&out).unwrap();
    let elf = synth::build(&Spec::default());
    for ps5 in [false, true] {
        let p = Program::parse(&if ps5 {
            synth::ps5_self(&elf, 0, 0)
        } else {
            synth::fake_self(&elf, 0, 0)
        })
        .unwrap();
        assert_eq!(p.ps5, ps5);
        let found = relift_orbis::discover(&p);
        let build = || {
            let mut callbacks = 0;
            let unit = emission::complete(
                &out,
                Some(found.emit_key(&p, false, "test", "orbis")),
                |sink| {
                    found.emit_unit(&p, false, None, "orbis", &mut |f| {
                        callbacks += 1;
                        sink(f);
                    });
                },
                |_| {},
            )
            .unwrap();
            assert!(unit.warning.is_none());
            assert_eq!(unit.reused, callbacks == 0);
            (callbacks, unit.files)
        };
        let cold = build();
        let snapshot = |paths: &[PathBuf]| {
            paths
                .iter()
                .map(|path| std::fs::read(path).unwrap())
                .collect::<Vec<_>>()
        };
        let original = snapshot(&cold.1);
        let warm = build();
        assert!(cold.0 > 0);
        assert_eq!(warm.1, cold.1);
        assert_eq!(warm.0, 0, "warm build entered the emitter");
        assert_eq!(snapshot(&warm.1), original);

        let (file, bytes) = (&cold.1[0], &original[0]);
        let mut edited = bytes.clone();
        edited[0] ^= 1;
        for damage in [&edited[..], &bytes[..bytes.len() / 2]] {
            write_if_changed(file, damage).unwrap();
            let repaired = build();
            assert!(repaired.0 > 0);
            assert_eq!(snapshot(&repaired.1), original);
        }
        write_if_changed(&out.join(emission::MANIFEST), b"partial").unwrap();
        assert!(build().0 > 0);
        assert_eq!(build().0, 0);
        #[cfg(unix)]
        {
            let target = out.join("same-bytes");
            write_if_changed(&target, bytes).unwrap();
            std::fs::remove_file(file).unwrap();
            std::os::unix::fs::symlink(&target, file).unwrap();
            assert!(build().0 > 0);
            assert!(file.symlink_metadata().unwrap().is_file());
            assert_eq!(std::fs::read(target).unwrap(), *bytes);
            assert_eq!(build().0, 0);
        }
    }
    std::fs::remove_dir_all(&out).unwrap();
}

#[test]
fn completed_c_identity_tracks_input_profile_options_and_tool() {
    let p = Program::parse(&synth::build(&Spec::default())).unwrap();
    let found = relift_orbis::discover(&p);
    let key = found.emit_key(&p, false, "test", "orbis");
    assert_ne!(key, found.emit_key(&p, false, "updated", "orbis"));
    assert_ne!(key, found.emit_key(&p, false, "test", "orbis_1"));
    assert_ne!(key, found.emit_key(&p, true, "test", "orbis"));
    let mut ps5 = p.clone();
    ps5.ps5 = !p.ps5;
    assert_ne!(key, found.emit_key(&ps5, false, "test", "orbis"));
    let mut changed = p;
    changed.image[0] = 0xcc;
    let other = relift_orbis::discover(&changed);
    assert_ne!(key, other.emit_key(&changed, false, "test", "orbis"));
}

#[test]
fn a_partial_c_unit_cannot_replace_a_completed_one() {
    let out = std::env::temp_dir().join(format!("orbis-emit-partial-{}", std::process::id()));
    let main = out.join("orbis");
    let companion = out.join("orbis_1");
    std::fs::create_dir_all(&main).unwrap();
    std::fs::create_dir_all(companion.join("unit.c")).unwrap();
    let emit = |sink: &mut dyn FnMut(relift_emit::File)| {
        for name in [relift_emit::PRELUDE_NAME, "shard0000.c", "unit.c"] {
            sink(relift_emit::File {
                name: name.into(),
                text: name.into(),
                fns: Vec::new(),
            });
        }
    };
    let key = || Some("test".into());
    assert!(
        !emission::complete(&main, key(), emit, |_| {})
            .unwrap()
            .reused
    );
    assert!(emission::complete(&companion, key(), emit, |_| {}).is_err());
    assert!(companion.join("shard0000.c").is_file());
    assert!(!companion.join(emission::MANIFEST).exists());
    std::fs::remove_dir(companion.join("unit.c")).unwrap();
    assert!(
        emission::complete(
            &main,
            key(),
            |_| panic!("completed module emitted again"),
            |_| {}
        )
        .unwrap()
        .reused
    );
    assert!(
        !emission::complete(&companion, key(), emit, |_| {})
            .unwrap()
            .reused
    );
    std::fs::remove_dir_all(out).unwrap();
}

#[test]
fn completed_discovery_does_not_explore_again() {
    let out = std::env::temp_dir().join(format!("orbis-discovery-{}", std::process::id()));
    let p = Program::parse(&synth::build(&Spec::default())).unwrap();
    let discover = |name: &str| {
        let path = out.join("analysis").join(name);
        let mut progress = 0;
        let (result, cached, error) =
            relift_orbis::discover_cached(&p, false, &path, "test", &mut |_| progress += 1);
        assert!(error.is_none());
        assert_eq!(cached, progress == 0);
        let mut c = Vec::new();
        result.emit_unit(&p, false, None, "orbis", &mut |f: relift_emit::File| {
            c.push((f.name, f.text));
        });
        (progress, c)
    };
    let cold = discover("0.zst");
    let warm = discover("0.zst");
    std::fs::remove_dir_all(out).unwrap();
    assert!(cold.0 > 0);
    assert_eq!(warm.1, cold.1);
    assert_eq!(warm.0, 0, "warm module performed discovery");
}

#[test]
fn changed_or_damaged_checkpoints_force_discovery() {
    let dir = std::env::temp_dir().join(format!("orbis-invalid-{}", std::process::id()));
    let path = dir.join("analysis/0.zst");
    let parse = |code| {
        Program::parse(&synth::build(&Spec {
            code,
            ..Spec::default()
        }))
        .unwrap()
    };
    let p = parse(vec![0xc3]);
    let changed = parse(vec![0x90, 0xc3]);
    let cached = |p: &Program, ordered: bool, tool: &str| {
        let mut progress = 0;
        let (result, hit, error) =
            relift_orbis::discover_cached(p, ordered, &path, tool, &mut |_| progress += 1);
        assert!(error.is_none());
        assert_eq!(hit, progress == 0);
        (result, hit)
    };
    assert!(!cached(&p, false, "first").1);
    assert!(cached(&p, false, "first").1);
    assert!(!cached(&changed, false, "first").1);
    assert!(!cached(&changed, false, "second").1);
    assert!(!cached(&changed, true, "second").1);
    let mut ps5 = changed;
    ps5.ps5 = true;
    assert!(!cached(&ps5, true, "second").1);
    let original = std::fs::read(&path).unwrap();
    let mut corrupted = original.clone();
    *corrupted.last_mut().unwrap() ^= 1;
    for damaged in [&original[..original.len() / 2], corrupted.as_slice()] {
        write_if_changed(&path, damaged).unwrap();
        let (rebuilt, hit) = cached(&ps5, true, "second");
        assert!(!hit);
        assert_eq!(rebuilt.instructions, 2);
        assert_eq!(std::fs::read(&path).unwrap(), original);
    }
    std::fs::remove_dir_all(dir).unwrap();
}

#[test]
fn interrupted_discovery_reuses_only_published_modules() {
    use std::io::{BufRead as _, Write as _};
    use std::process::Stdio;

    const CHILD: &str = "RELIFT_TEST_ORBIS_DISCOVERY_CHILD";
    const TEST: &str = "tests::interrupted_discovery_reuses_only_published_modules";
    const READY: &str = "second module entered discovery";
    let child_dir = std::env::var_os(CHILD);
    let dir = child_dir.clone().map_or_else(
        || std::env::temp_dir().join(format!("orbis-interrupted-{}", std::process::id())),
        PathBuf::from,
    );
    let paths = [dir.join("analysis/0.zst"), dir.join("analysis/1.zst")];
    let discover = |i: usize, on: &mut dyn FnMut(Progress)| {
        let mut p = Program::parse(&synth::build(&Spec::default())).unwrap();
        p.image[0] ^= u8::try_from(i).unwrap();
        let (_, hit, error) = relift_orbis::discover_cached(&p, false, &paths[i], "test", on);
        assert!(error.is_none());
        hit
    };
    if child_dir.is_some() {
        assert!(!discover(0, &mut |_| {}));
        discover(1, &mut |_| {
            println!("{READY}");
            std::io::stdout().flush().unwrap();
            std::io::stdin().read_line(&mut String::new()).unwrap();
        });
        panic!("interrupted child resumed");
    }
    let mut child = relift_proc::command(std::env::current_exe().unwrap())
        .args(["--exact", TEST, "--nocapture"])
        .env(CHILD, &dir)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .spawn()
        .unwrap();
    let output = std::io::BufReader::new(child.stdout.take().unwrap());
    let ready = output
        .lines()
        .map_while(Result::ok)
        .any(|line| line.contains(READY));
    child.kill().unwrap();
    assert!(!child.wait().unwrap().success());
    assert!(ready);
    assert!(paths[0].is_file());
    assert!(!paths[1].exists());
    assert!(discover(0, &mut |_| panic!(
        "completed module was rediscovered"
    )));
    assert!(!discover(1, &mut |_| {}));
    std::fs::remove_dir_all(dir).unwrap();
}

#[test]
fn an_unwritable_checkpoint_leaves_discovery_usable() {
    let dir = std::env::temp_dir().join(format!("orbis-blocked-{}", std::process::id()));
    let path = dir.join("analysis/0.zst");
    std::fs::create_dir_all(&path).unwrap();
    let p = Program::parse(&synth::build(&Spec::default())).unwrap();
    let (found, hit, error) = relift_orbis::discover_cached(&p, false, &path, "test", &mut |_| {});
    assert!(!hit);
    assert!(error.is_some());
    assert_eq!(found.instructions, 1);
    assert!(path.is_dir());
    std::fs::remove_dir_all(dir).unwrap();
}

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
        let text = program_c(
            &[&p],
            (&shaders::Shaders::default(), &tls::Tls::default()),
            &Launch::snapshot(p.ps5, "sample".into(), None).unwrap(),
            (&segments(&p).unwrap(), &modules::DataBindings::default()),
            &p.imports,
            (&["orbis".into()], false),
        )
        .unwrap();
        assert!(text.contains(&format!(".gfx10 = {ps5},")), "{text}");
        let (setup, _) = text.split_once("rl_settings_args(argc, argv)").unwrap();
        let model = if ps5 { "DualSense" } else { "DualShock 4" };
        assert!(setup.contains(&format!(r#""p1", "{model}", 20,"#)));
        assert!(setup.contains("rl_ports_declare(rl_orbis_ports, rl_orbis_ports_count)"));
        if ps5 {
            let (_, main) = text.split_once("int main(").unwrap();
            let (before_run, _) = main
                .split_once("rl_orbis_run_with_companions(&program, NULL, 0)")
                .unwrap();
            assert!(
                before_run.contains("rl_orbis_set_memory_parameters(469762048ull, false)"),
                "PS5 program.c did not set the default memory parameters before runtime entry"
            );
        } else {
            assert!(!text.contains("rl_orbis_set_memory_parameters"));
        }
        assert!(text.contains(".kernels = NULL, .kernel_count = 0"));
        assert!(text.contains(".imports = NULL, .import_count = 0"));
    }
}

#[test]
fn ps5_package_memory_is_snapshotted_for_program_c() {
    let app = std::env::temp_dir().join(format!("orbis-memory-snapshot-{}", std::process::id()));
    let sys = app.join("sce_sys");
    std::fs::create_dir_all(&sys).unwrap();
    let p = Program::parse(&synth::ps5_self(&synth::build(&Spec::default()), 0, 0)).unwrap();
    let emit = |launch: &Launch| {
        program_c(
            &[&p],
            (&shaders::Shaders::default(), &tls::Tls::default()),
            launch,
            (&segments(&p).unwrap(), &modules::DataBindings::default()),
            &[],
            (&["orbis".into()], false),
        )
        .unwrap()
    };
    for name in ["param.json", "target-param.json", "origin-param.json"] {
        let path = sys.join(name);
        write_if_changed(
            &path,
            br#"{"applicationCategoryType":0,"attribute3":4194368,"kernel":{"flexibleMemorySize":"0x14000000"}}"#,
        )
        .unwrap();
        let launch = Launch::snapshot(p.ps5, "sample".into(), Some(&app)).unwrap();
        write_if_changed(&path, br#"{"attribute3":64}"#).unwrap();
        let fresh = Launch::snapshot(p.ps5, "sample".into(), Some(&app)).unwrap();
        std::fs::remove_file(path).unwrap();
        let text = emit(&launch);
        let (_, main) = text.split_once("int main(").unwrap();
        let (_, boot) = main.split_once("relift_info_main());").unwrap();
        let (before_run, _) = boot
            .split_once("rl_orbis_run_with_companions(&program, NULL, 0)")
            .unwrap();
        assert!(text.contains(
            "extern int rl_orbis_set_memory_parameters(uint64_t flexible_bytes, bool extended);"
        ));
        assert!(before_run.contains("rl_orbis_set_memory_parameters(335544320ull, true)"));
        assert!(emit(&fresh).contains("rl_orbis_set_memory_parameters(469762048ull, false)"));
    }
    let path = sys.join("param.json");
    write_if_changed(&path, br#"{"attribute3":4194304}"#).unwrap();
    let only_extended = Launch::snapshot(p.ps5, "sample".into(), Some(&app)).unwrap();
    assert!(emit(&only_extended).contains("rl_orbis_set_memory_parameters(469762048ull, true)"));
    write_if_changed(
        &path,
        br#"{"applicationCategoryType":65536,"attribute3":4194304,"kernel":{"flexibleMemorySize":335544320}}"#,
    )
    .unwrap();
    let media = Launch::snapshot(p.ps5, "sample".into(), Some(&app)).unwrap();
    assert!(!emit(&media).contains("rl_orbis_set_memory_parameters"));
    std::fs::remove_dir_all(app).unwrap();
}

#[test]
fn ps5_package_memory_does_not_guess_param_precedence() {
    let app = std::env::temp_dir().join(format!("orbis-param-precedence-{}", std::process::id()));
    let sys = app.join("sce_sys");
    std::fs::create_dir_all(&sys).unwrap();
    let origin = sys.join("origin-param.json");
    let target = sys.join("target-param.json");
    let param = sys.join("param.json");
    let snapshot = || Launch::snapshot(true, "sample".into(), Some(&app));
    write_if_changed(&origin, br#"{"attribute3":4194304}"#).unwrap();
    write_if_changed(
        &target,
        br#"{"attribute3":4194368,"kernel":{"flexibleMemorySize":469762048}}"#,
    )
    .unwrap();
    assert!(snapshot().is_ok());
    write_if_changed(
        &target,
        br#"{"attribute3":4194304,"kernel":{"flexibleMemorySize":335544320}}"#,
    )
    .unwrap();
    assert_eq!(
        snapshot().err().unwrap().to_string(),
        "ambiguous PS5 package memory parameters: target-param.json conflicts with origin-param.json; effective file precedence is unverified"
    );
    write_if_changed(&param, br#"{"attribute3":4194304}"#).unwrap();
    assert_eq!(
        snapshot().err().unwrap().to_string(),
        "ambiguous PS5 package memory parameters: param.json conflicts with target-param.json; effective file precedence is unverified"
    );
    std::fs::remove_dir_all(app).unwrap();
}

#[test]
fn ps5_package_memory_rejects_bad_fields_instead_of_defaulting() {
    let app = std::env::temp_dir().join(format!("orbis-param-invalid-{}", std::process::id()));
    let sys = app.join("sce_sys");
    std::fs::create_dir_all(&sys).unwrap();
    let path = sys.join("param.json");
    for (json, field) in [
        (&b"{"[..], "param.json"),
        (&br#"{"kernel":4}"#[..], "kernel"),
        (
            &br#"{"kernel":{"flexibleMemorySize":-1}}"#[..],
            "kernel.flexibleMemorySize",
        ),
        (&br#"{"attribute3":"4194304"}"#[..], "attribute3"),
        (
            &br#"{"applicationCategoryType":null}"#[..],
            "applicationCategoryType",
        ),
    ] {
        write_if_changed(&path, json).unwrap();
        let error = Launch::snapshot(true, "sample".into(), Some(&app))
            .err()
            .unwrap()
            .to_string();
        assert!(
            error.contains("sce_sys") && error.contains("param.json") && error.contains(field),
            "{error}"
        );
        assert!(Launch::snapshot(false, "sample".into(), Some(&app)).is_ok());
    }
    std::fs::remove_dir_all(app).unwrap();
}

fn app_param_fixture(name: &str) -> PathBuf {
    let app = std::env::temp_dir().join(format!("orbis-app-param-{name}-{}", std::process::id()));
    std::fs::create_dir_all(app.join("sce_sys")).unwrap();
    app
}

fn app_param_runner(p: &Program, launch: &Launch) -> String {
    program_c(
        &[p],
        (&shaders::Shaders::default(), &tls::Tls::default()),
        launch,
        (&segments(p).unwrap(), &modules::DataBindings::default()),
        &[],
        (&["orbis".into()], false),
    )
    .unwrap()
}

#[test]
fn ps5_app_params_snapshot_merges_only_specified_selectors() {
    let app = app_param_fixture("snapshot");
    let sys = app.join("sce_sys");
    let p = Program::parse(&synth::ps5_self(&synth::build(&Spec::default()), 0, 0)).unwrap();
    let snapshot = || Launch::snapshot(p.ps5, "sample".into(), Some(&app)).unwrap();
    write_if_changed(
        &sys.join("param.json"),
        br#"{"userDefinedParam2":0,"userDefinedParam4":2147483647,"userDefinedParam5":"irrelevant"}"#,
    )
    .unwrap();
    write_if_changed(
        &sys.join("target-param.json"),
        br#"{"userDefinedParam1":-2147483648,"userDefinedParam2":0}"#,
    )
    .unwrap();
    let sparse = snapshot();
    write_if_changed(
        &sys.join("origin-param.json"),
        br#"{"userDefinedParam3":-17,"userDefinedParam4":2147483647}"#,
    )
    .unwrap();
    let full = snapshot();
    std::fs::remove_dir_all(app).unwrap();
    let sparse = app_param_runner(&p, &sparse);
    let full = app_param_runner(&p, &full);
    assert!(full.contains(
        "static const rl_orbis_app_param app_params[] = {\n    { 1u, INT32_MIN },\n    { 2u, 0 },\n    { 3u, -17 },\n    { 4u, 2147483647 },\n};"
    ));
    assert!(sparse.contains(
        "static const rl_orbis_app_param app_params[] = {\n    { 1u, INT32_MIN },\n    { 2u, 0 },\n    { 4u, 2147483647 },\n};"
    ));
    assert!(full.contains("#include \"app_content_runner.h\""));
    let (_, boot) = full.split_once("relift_info_main());").unwrap();
    let (before_run, _) = boot
        .split_once("rl_orbis_run_with_companions(&program,")
        .unwrap();
    assert!(before_run.contains(
        "if (!rl_orbis_app_content_set_params(app_params, 4))\n        return rl_finish_main(1);"
    ));
    assert_eq!(full.matches("rl_orbis_app_content_set_params").count(), 1);
    assert!(sparse.contains("rl_orbis_app_content_set_params(app_params, 3)"));
}

#[test]
fn ps5_app_params_reject_nonintegers_and_overflow() {
    let app = app_param_fixture("invalid");
    let path = app.join("sce_sys/origin-param.json");
    for value in [
        "null",
        "true",
        "\"8\"",
        "{}",
        "[]",
        "1.0",
        "1e0",
        "2147483648",
        "-2147483649",
    ] {
        write_if_changed(
            &path,
            format!("{{\"userDefinedParam3\":{value}}}").as_bytes(),
        )
        .unwrap();
        let error = Launch::snapshot(true, "sample".into(), Some(&app))
            .err()
            .unwrap_or_else(|| panic!("accepted invalid userDefinedParam3: {value}"))
            .to_string();
        assert!(error.contains("origin-param.json") && error.contains("userDefinedParam3"));
    }
    std::fs::remove_dir_all(app).unwrap();
}

#[test]
fn ps5_app_params_reject_conflicting_explicit_values() {
    let app = app_param_fixture("conflict");
    let sys = app.join("sce_sys");
    write_if_changed(&sys.join("param.json"), br#"{"userDefinedParam1":11}"#).unwrap();
    write_if_changed(&sys.join("target-param.json"), br#"{}"#).unwrap();
    write_if_changed(
        &sys.join("origin-param.json"),
        br#"{"userDefinedParam1":0}"#,
    )
    .unwrap();
    let error = Launch::snapshot(true, "sample".into(), Some(&app))
        .err()
        .expect("accepted conflicting userDefinedParam1 values")
        .to_string();
    assert!(error.contains("userDefinedParam1") && error.contains("origin-param.json"));
    assert!(error.contains("param.json conflicts with"));
    std::fs::remove_dir_all(app).unwrap();
}

#[test]
fn app_params_do_not_change_ps4_or_an_empty_ps5_launch() {
    let app = app_param_fixture("isolation");
    let path = app.join("sce_sys/param.json");
    let elf = synth::build(&Spec::default());
    let ps4 = Program::parse(&synth::fake_self(&elf, 0, 0)).unwrap();
    let ps5 = Program::parse(&synth::ps5_self(&elf, 0, 0)).unwrap();
    write_if_changed(
        &path,
        br#"{"userDefinedParam1":31,"userDefinedParam2":null}"#,
    )
    .unwrap();
    let ps4_launch = Launch::snapshot(ps4.ps5, "sample".into(), Some(&app)).unwrap();
    write_if_changed(&path, br#"{"userDefinedParam5":31}"#).unwrap();
    let ps5_launch = Launch::snapshot(ps5.ps5, "sample".into(), Some(&app)).unwrap();
    std::fs::remove_dir_all(app).unwrap();
    for text in [
        app_param_runner(&ps4, &ps4_launch),
        app_param_runner(&ps5, &ps5_launch),
    ] {
        assert!(!text.contains("app_content_runner.h"));
        assert!(!text.contains("rl_orbis_app_content_set_params"));
        assert!(!text.contains("rl_orbis_app_param"));
    }
}

#[test]
fn staged_image_metadata_retains_main_and_companion_elf_ranges() {
    const PAGE: usize = 0x4000;
    let mut data = [0u8; 0x80];
    data[0x10..0x14].copy_from_slice(&[1, 0x1b, 0x03, 0xff]);
    data[0x14..0x18].copy_from_slice(&0x2ci32.to_le_bytes());
    data[0x40..0x44].copy_from_slice(&12u32.to_le_bytes());
    data[0x48..0x4d].copy_from_slice(&[1, 0, 1, 0x78, 16]);
    let mut elf = synth::build_split(
        &Spec {
            code: vec![0xc3, 0xcc, 0xcc],
            ps5_tags: true,
            ..Spec::default()
        },
        &data,
    );
    let count = u16::from_le_bytes(elf[0x38..0x3a].try_into().unwrap());
    elf[0x38..0x3a].copy_from_slice(&(count + 1).to_le_bytes());
    let at = 0x40 + 56 * usize::from(count);
    let header = synth::BASE + PAGE as u64 + 0x10;
    let words = [
        u64::from(elf::PT_GNU_EH_FRAME) | (4 << 32),
        2 * PAGE as u64 + 0x10,
        header,
        header,
        12,
        12,
        4,
    ];
    for (i, word) in words.into_iter().enumerate() {
        elf[at + 8 * i..at + 8 * (i + 1)].copy_from_slice(&word.to_le_bytes());
    }
    let main = Program::parse(&elf).unwrap();
    let companion = Program::parse_at(&elf, 0x1000_0000).unwrap();
    let mut mapped = segments(&main).unwrap();
    mapped.extend(segments(&companion).unwrap());
    let text = program_c(
        &[&main, &companion],
        (&shaders::Shaders::default(), &tls::Tls::default()),
        &Launch::snapshot(main.ps5, "sample".into(), None).unwrap(),
        (&mapped, &modules::DataBindings::default()),
        &[],
        (&["orbis".into(), "orbis_1".into()], false),
    )
    .unwrap();
    assert!(text.contains(".images = orbis_images, .image_count = 2,"));
    for (i, program) in [&main, &companion].into_iter().enumerate() {
        let base = program.base;
        assert!(text.contains(&format!(
            ".base = {base:#x}ull, .segments = orbis_image_{i}_segments, .segment_count = 2"
        )));
        assert!(text.contains(&format!("{{ {base:#x}ull, 0x3ull, 5u }},")));
        assert!(text.contains(&format!(
            ".eh_frame_hdr = {{ {:#x}ull, 0xcull }}, .eh_frame = {{ {:#x}ull, 0x14ull }}",
            base + 0x4010,
            base + 0x4040
        )));
    }
}

#[test]
fn a_graphics_call_binds_its_header_and_program() {
    let mut image = vec![0u8; 768];
    image[..3].copy_from_slice(&[0x48, 0x8d, 0x35]);
    image[3..7].copy_from_slice(&(128i32 - 7).to_le_bytes());
    image[7..10].copy_from_slice(&[0x48, 0x8d, 0x15]);
    image[10..14].copy_from_slice(&(512i32 - 14).to_le_bytes());
    image[14..21].copy_from_slice(&[0xe8, 1, 0, 0, 0, 0xc3, 0xc3]);
    let h = &mut image[128..224];
    h[..8].copy_from_slice(b"1234\x18\0\0\0");
    h[24..32].copy_from_slice(&(320i64 - 152).to_le_bytes());
    h[32..40].copy_from_slice(&(256i64 - 160).to_le_bytes());
    h[68..72].copy_from_slice(&32u32.to_le_bytes());
    h[90] = 1;
    h[92] = 5;
    h[91] = 9;
    for (at, words) in [
        (256, &[6u32, 0, 8, 0, 9, 0, 10, 0, 11, 8][..]),
        (
            320,
            &[0x1c4, 0, 0x1c5, 9, 0x1b3, 2, 0x1b4, 2, 0x1b6, 0, 0x1b8, 0][..],
        ),
        (
            512,
            &[
                0x7e000200, 0x7e020201, 0x7e040202, 0x7e060203, 0xf800180f, 0x03020100, 0xbf810000,
                0xfeedface,
            ][..],
        ),
    ] {
        for (dst, word) in image[at..].as_chunks_mut::<4>().0.iter_mut().zip(words) {
            dst.copy_from_slice(&word.to_le_bytes());
        }
    }
    use sha2::{Digest, Sha256};
    let snapshot = std::cell::RefCell::new(Sha256::new());
    let emit = |code: Vec<u8>| {
        let elf = synth::build(&Spec {
            code,
            ps5_tags: true,
            ..Spec::default()
        });
        let p = Program::parse(&synth::ps5_self(&elf, 0, 0)).unwrap();
        let mut shaders = shaders::Shaders::default();
        shaders.discover(&p, &relift_orbis::discover(&p)).unwrap();
        let output = program_c(
            &[&p],
            (&shaders, &tls::Tls::default()),
            &Launch::snapshot(p.ps5, "sample".into(), None).unwrap(),
            (&segments(&p).unwrap(), &modules::DataBindings::default()),
            &p.imports,
            (&["orbis".into()], false),
        )
        .unwrap();
        if let Some((_, rows)) = output.split_once("static const uint32_t ps_code0") {
            let (rows, _) = rows.split_once("\n};\n").unwrap();
            snapshot.borrow_mut().update(rows);
        }
        output
    };
    let mut persp = image.clone();
    persp[332] = 2;
    persp[356] = 1;
    persp[286] = 12;
    for (dst, word) in persp[512..544].as_chunks_mut::<4>().0.iter_mut().zip([
        0xbefc0304u32,
        0xc8080000,
        0xc8090001,
        0xc80c0100,
        0xc80d0101,
        0xf8001803,
        0x0302,
        0xbf810000,
    ]) {
        *dst = word.to_le_bytes();
    }
    assert!(emit(persp.clone()).contains(".requirements = 256 "));
    for (at, mask) in [
        (512, 1),
        (516, 1),
        (517, 4),
        (521, 1),
        (522, 4),
        (524, 1),
        (528, 1),
        (356, 1),
        (340, 1),
        (536, 2),
        (286, 3),
    ] {
        let mut bad = persp.clone();
        bad[at] ^= mask;
        assert!(
            emit(bad).contains(".graphics_count = 0"),
            "perspective byte {at}"
        );
    }
    let mut flat = image.clone();
    flat[356] = 1;
    for (dst, word) in flat[512..544].as_chunks_mut::<4>().0.iter_mut().zip([
        0xbefc0304u32,
        0xc8020002,
        0xc8060102,
        0xc80a0202,
        0xc80e0302,
        0xf800180f,
        0x03020100,
        0xbf810000,
    ]) {
        *dst = word.to_le_bytes();
    }
    assert!(emit(flat.clone()).contains(".requirements = 192 "));
    for at in [512, 516, 517, 356, 340, 536] {
        let mut bad = flat.clone();
        bad[at] ^= 4;
        assert!(emit(bad).contains(".graphics_count = 0"), "flat byte {at}");
    }
    let fp16 = |pack: &[u32]| {
        let mut b = flat.clone();
        b[332] = 4;
        b[286] = 12;
        let mut tail = pack.to_vec();
        tail.extend([0xf8001c0f, 0xffff0504, 0xbf810000]);
        b[196] = (20 + tail.len() * 4) as u8;
        for (dst, word) in b[532..].as_chunks_mut::<4>().0.iter_mut().zip(tail) {
            *dst = word.to_le_bytes();
        }
        b
    };
    let narrow = fp16(&[0x5e080300, 0x5e0a0702]);
    let wide = fp16(&[0xd52f0004, 0x02020300, 0xd52f0005, 0x02020702]);
    let mut snorm = fp16(&[0xd7680004, 0x02020300, 0xd7680005, 0x02020702]);
    snorm[332] = 6;
    snorm[357] &= 0x7f;
    assert!(emit(snorm.clone()).contains(".requirements = 192 "));
    for (at, mask) in [
        (286, 1),
        (286, 128),
        (357, 128),
        (533, 128),
        (539, 32),
        (552, 4),
        (553, 4),
        (549, 4),
    ] {
        let mut bad = snorm.clone();
        bad[at] ^= mask;
        assert!(emit(bad).contains(".graphics_count = 0"), "SNORM byte {at}");
    }
    let translated = emit(narrow.clone());
    assert!(translated.contains(".requirements = 192 "));
    let module = |c: String| {
        c.split_once("ps_spv0[] = {")
            .unwrap()
            .1
            .split_once("};")
            .unwrap()
            .0
            .to_owned()
    };
    assert_eq!(module(translated), module(emit(wide)));
    for (at, bit) in [(532, 8), (533, 1), (533, 16), (286, 12), (332, 1)] {
        let mut bad = narrow.clone();
        bad[at] ^= bit;
        assert!(emit(bad).contains(".graphics_count = 0"), "PKRTZ byte {at}");
    }
    for (format, tail) in [
        (
            0x4444u32,
            &[
                0x5e080300u32,
                0x5e0a0702,
                0xf800140f,
                0xffff0504,
                0xf800041f,
                0xffff0405,
                0xf800042f,
                0xffff0404,
                0xf8000c3f,
                0xffff0505,
                0xbf810000,
            ][..],
        ),
        (
            0x74,
            &[
                0x5e080300, 0xd76a0005, 0x02020702, 0xf8001403, 0xffffff04, 0xf8000c13, 0xffffff05,
                0xbf810000,
            ][..],
        ),
    ] {
        let mut mrt = narrow.clone();
        mrt[332..336].copy_from_slice(&format.to_le_bytes());
        mrt[196] = (20 + 4 * tail.len()) as u8;
        for (dst, word) in mrt[532..].as_chunks_mut::<4>().0.iter_mut().zip(tail) {
            *dst = word.to_le_bytes();
        }
        let text = emit(mrt.clone());
        assert!(text.contains(".requirements = 704 "));
        assert!(text.contains(&format!(".color_format = {format},")));
        let first = if format == 0x74 { 544 } else { 540 };
        for (at, bit) in [
            (first, 1),
            (first + 1, 16),
            (first + 1, 8),
            (first + 1, 4),
            (first + 4, 128),
            (first + 8, 16),
            (first + 9, 16),
            (first + 9, 8),
            (first + 12, 128),
            (333, 128),
        ] {
            let mut bad = mrt.clone();
            bad[at] ^= bit;
            assert!(
                emit(bad).contains(".graphics_count = 0"),
                "MRT {format} byte {at}"
            );
        }
    }
    flat[332] = 2;
    flat[520..536].copy_from_slice(&[2, 1, 6, 200, 3, 24, 0, 248, 0, 1, 0, 0, 0, 0, 129, 191]);
    assert!(emit(flat).contains(".requirements = 64 "));
    let mut packed = image.clone();
    packed[0] = 0xc3;
    packed[120..124].copy_from_slice(&384u32.to_le_bytes());
    packed[124..128].copy_from_slice(&32u32.to_le_bytes());
    packed.copy_within(120..544, 121);
    packed.truncate(545);
    assert!(emit(packed.clone()).contains(".graphics_count = 1"));
    for at in [121, 125, 153, 161, 197, 219, 529] {
        let mut bad = packed.clone();
        bad[at] ^= 255;
        assert!(
            emit(bad).contains(".graphics_count = 0"),
            "packed byte {at}"
        );
    }
    let mut overflow = packed.clone();
    overflow[121..125].fill(255);
    assert!(emit(overflow).contains(".graphics_count = 0"));
    let mut outside = packed.clone();
    outside[153..161].copy_from_slice(&(-32i64).to_le_bytes());
    assert!(emit(outside).contains(".graphics_count = 0"));
    let mut primitive = image.clone();
    primitive[218] = 2;
    let shader = [
        0x9390_ff03u32,
        0x80008,
        0x8713_ff03,
        255,
        0x8f118c10,
        0x887c1311,
        0xbf800000,
        0xbf900009,
        0x819210c0,
        0x90fe12c1,
        0xf8000941,
        0,
        0x819513c0,
        0x90fe15c1,
        0x361a0a81,
        0x361c0a82,
        0x341a1a82,
        0x341c1c81,
        0x4a1a1ac1,
        0x4a1c1cc1,
        0x7e140b0d,
        0x7e160b0e,
        0x7e1802f2,
        0x7e1e0280,
        0xf80000d4,
        0x80000,
        0xf80008cf,
        0xc0f0b0a,
        0xbf810000,
    ];
    primitive[196..200].copy_from_slice(&(shader.len() as u32 * 4).to_le_bytes());
    for (at, words) in [
        (256, &[6, 0, 200, 0, 201, 0, 138, 0, 139, 0][..]),
        (
            320,
            &[
                0x1b1, 128, 0x1c3, 0x44, 0x207, 0x1240000, 0x1c2, 1, 0x2d3, 1, 0x2e4, 0,
            ],
        ),
        (512, &shader),
    ] {
        for (dst, word) in primitive[at..].as_chunks_mut::<4>().0.iter_mut().zip(words) {
            dst.copy_from_slice(&word.to_le_bytes());
        }
    }
    primitive[220] = 6;
    primitive[256] = 0x80;
    primitive[296] = 0x80;
    primitive[300] = 2;
    let mut duplicate = primitive.clone();
    duplicate[296] = 138;
    assert!(emit(duplicate).contains(".graphics_count = 0"));
    let mut context = primitive.clone();
    for at in [352, 360] {
        context[at..at + 4].copy_from_slice(&6u32.to_le_bytes());
    }
    assert!(emit(context).contains(".graphics_count = 0"));
    let mut raw = primitive.clone();
    raw[324] = 0;
    raw[332] = 4;
    raw[340..344].fill(0);
    raw[292] = 4;
    let body = [
        0x8f808408u32,
        0x90028c09,
        0x8f028202,
        0x8701ff01,
        65535,
        0x8801ff01,
        65536,
        0xbe8303ff,
        0x30000000,
        0xf4200400,
        0xfa000030,
        0x340e0a84,
        0xe0381000,
        0x80000a07,
        0xbf8c0070,
        0x7e1c0210,
        0xf80008cf,
        0x0d0c0b0a,
        0xf800020f,
        0x0e0e0c0e,
        0xbf810000,
    ];
    raw[196..200].copy_from_slice(&((14 + body.len() as u32) * 4).to_le_bytes());
    for (dst, word) in raw[568..].as_chunks_mut::<4>().0.iter_mut().zip(body) {
        *dst = word.to_le_bytes();
    }
    let out = emit(raw.clone());
    for field in [
        ".requirements = 15",
        ".raw_pair = 1",
        ".raw_base_lshift = 4",
        ".raw_size_word = 2",
        ".raw_size_rshift = 12",
        ".raw_size_lshift = 2",
    ] {
        assert_eq!(out.matches(field).count(), 2, "{field}");
    }
    for (index, bit) in [
        (0, 1u32),
        (1, 2),
        (4, 1),
        (6, 1),
        (8, 1 << 23),
        (9, 2),
        (12, 1 << 13),
        (13, 1 << 16),
        (14, 1),
        (15, 1),
    ] {
        let mut bad = raw.clone();
        let at = 568 + index * 4;
        bad[at..at + 4].copy_from_slice(&(body[index] ^ bit).to_le_bytes());
        assert!(
            emit(bad).contains(".graphics_count = 0"),
            "raw word {index}"
        );
    }
    let mut indexed = raw.clone();
    let mut words = body[..9].to_vec();
    words.extend([
        0xf4201ac0, 0xfa000034, 0xbf8cc07f, 0x876a8f6b, 0x906b846b, 0xd5690007, 0x02020a6b,
        0x4a0e0e6a, 0xe0381000, 0x80000a07, 0xbf8c0070, 0x7e1c02f2,
    ]);
    words.extend_from_slice(&body[16..]);
    indexed[196..200].copy_from_slice(&((14 + words.len() as u32) * 4).to_le_bytes());
    for (dst, word) in indexed[568..].as_chunks_mut::<4>().0.iter_mut().zip(&words) {
        *dst = word.to_le_bytes();
    }
    assert_eq!(
        emit(indexed.clone()).matches(".requirements = 15").count(),
        2
    );
    for (index, bit) in [(11, 1 << 8), (12, 1), (14, 1 << 15), (15, 1 << 12), (16, 4)] {
        let mut bad = indexed.clone();
        let at = 568 + index * 4;
        bad[at..at + 4].copy_from_slice(&(words[index] ^ bit).to_le_bytes());
        assert!(
            emit(bad).contains(".graphics_count = 0"),
            "indexed word {index}"
        );
    }
    let mut scheduled = raw.clone();
    let mut flow = vec![
        0x7e1c02f2, 0x90028c09, 0xbe830380, 0x8f808408, 0x876a01ff, 65535, 0x8f828202, 0xbe8303ff,
        0x30021000, 0x8801ff6a, 65536,
    ];
    flow.extend_from_slice(&words[9..20]);
    flow.extend_from_slice(&body[16..]);
    scheduled[196..200].copy_from_slice(&((14 + flow.len() as u32) * 4).to_le_bytes());
    for (dst, word) in scheduled[568..]
        .as_chunks_mut::<4>()
        .0
        .iter_mut()
        .zip(&flow)
    {
        *dst = word.to_le_bytes();
    }
    assert_eq!(
        emit(scheduled.clone())
            .matches(".requirements = 15")
            .count(),
        2
    );
    for (index, bit) in [(2, 1), (4, 1 << 8), (6, 2), (8, 1 << 23), (9, 1)] {
        let mut bad = scheduled.clone();
        let at = 568 + index * 4;
        bad[at..at + 4].copy_from_slice(&(flow[index] ^ bit).to_le_bytes());
        assert!(
            emit(bad).contains(".graphics_count = 0"),
            "scheduled word {index}"
        );
    }
    let mut conditional = raw.clone();
    let mut guarded = flow[..14].to_vec();
    guarded.extend([
        0x7e140280, 0x7e160280, 0x7e180280, 0x7e1a02f2, 0x876a816b, 0xbf076a80, 0xbf850007,
    ]);
    guarded.extend_from_slice(&flow[14..21]);
    guarded.push(0xbf8c3f70);
    guarded.extend_from_slice(&body[16..]);
    conditional[196..200].copy_from_slice(&((14 + guarded.len() as u32) * 4).to_le_bytes());
    for (dst, word) in conditional[568..]
        .as_chunks_mut::<4>()
        .0
        .iter_mut()
        .zip(&guarded)
    {
        *dst = word.to_le_bytes();
    }
    assert_eq!(
        emit(conditional.clone())
            .matches(".requirements = 15")
            .count(),
        2
    );
    for (index, bit) in [(14, 1 << 17), (19, 4 << 8), (20, 1), (20, 0x8000), (28, 1)] {
        let mut bad = conditional.clone();
        let at = 568 + index * 4;
        bad[at..at + 4].copy_from_slice(&(guarded[index] ^ bit).to_le_bytes());
        assert!(
            emit(bad).contains(".graphics_count = 0"),
            "conditional word {index}"
        );
    }
    let mut param = primitive.clone();
    param[324] = 0;
    param[332] = 4;
    param[340..344].fill(0);
    param.copy_within(616..624, 608);
    param[616..620].copy_from_slice(&0xf800020fu32.to_le_bytes());
    param[620..624].copy_from_slice(&0x0c0c0f0cu32.to_le_bytes());
    assert_eq!(
        emit(param.clone()).matches(".requirements = 11 ").count(),
        2
    );
    for (at, mask) in [
        (324, 128),
        (332, 64),
        (340, 1),
        (616, 1),
        (617, 8),
        (620, 16),
        (623, 16),
    ] {
        let mut bad = param.clone();
        bad[at] ^= mask;
        assert!(emit(bad).contains(".graphics_count = 0"), "param byte {at}");
    }
    param[616] = 3;
    param[622..624].fill(255);
    assert_eq!(emit(param).matches(".requirements = 3 ").count(), 2);
    let variants = emit(primitive.clone());
    assert_eq!(variants.matches(".stage = 2,").count(), 2);
    assert_eq!(variants.matches(".requirements = 1 ").count(), 2);
    for (word, mask) in [(11, 1u32), (14, 1 << 9), (25, 1 << 16), (27, 2)] {
        let mut bad = primitive.clone();
        let at = 512 + word * 4;
        bad[at..at + 4].copy_from_slice(&(shader[word] ^ mask).to_le_bytes());
        assert!(emit(bad).contains(".graphics_count = 0"), "word {word}");
    }
    for wave in [32, 64] {
        assert!(variants.contains(&format!(".wave_size = {wave}")));
    }
    primitive[324] = 0;
    assert!(emit(primitive).contains(".graphics_count = 0"));
    let text = emit(image.clone());
    assert!(text.contains(".graphics = graphics, .graphics_count = 1"));
    assert!(text.contains("0x07230203,"));
    assert!(text.contains(".stage = 1, .user_sgprs = 4, .rsrc1_mode = 0x0, .ps_input_addr = 0x2, .color_format = 9, .wave_size = 64"));
    let mut wave32 = image.clone();
    wave32[357] = 0x80;
    assert!(emit(wave32).contains(".wave_size = 32"));
    let mut ar = image.clone();
    ar[332] = 3;
    ar[528] = 9;
    assert!(emit(ar.clone()).contains(".requirements = 4 "));
    ar[528] = 3;
    assert!(emit(ar.clone()).contains(".requirements = 36 "));
    for (at, value) in [(528, 1), (528, 15), (532, 4), (533, 4)] {
        let mut bad = ar.clone();
        bad[at] = value;
        assert!(emit(bad).contains(".graphics_count = 0"));
    }
    let mut compressed = image.clone();
    compressed[332] = 4;
    compressed[529] = 0x1c;
    compressed[534..536].fill(0xff);
    let packed = emit(compressed.clone());
    assert!(packed.contains(".color_format = 4"));
    for row in [&text, &packed] {
        assert!(row.contains(".requirements = 4"));
    }
    let mut convert = compressed.clone();
    convert[286] = 12;
    for (chunk, word) in convert[512..528].as_chunks_mut::<4>().0.iter_mut().zip([
        0xd52f_0000u32,
        0x0000_0200,
        0xd52f_0001,
        0x0200_0602,
    ]) {
        chunk.copy_from_slice(&word.to_le_bytes());
    }
    assert!(emit(convert.clone()).contains(".requirements = 4"));
    for (format, opcode) in [(5, 873u32), (7, 874), (8, 875)] {
        let mut ints = convert.clone();
        ints[332] = format;
        for (dst, src) in [(10u32, 0u32), (11, 2)] {
            let at = 512 + (src as usize) * 4;
            let op = 0xd400_0000 | (opcode << 16) | dst;
            ints[at..at + 4].copy_from_slice(&op.to_le_bytes());
            ints[at + 4..at + 8]
                .copy_from_slice(&(src | ((src + 1) << 9) | (128 << 18)).to_le_bytes());
        }
        ints[532..534].copy_from_slice(&[10, 11]);
        assert!(emit(ints.clone()).contains(".requirements = 4"));
        for (at, value) in [(332, 6), (513, 128), (516, 4), (519, 32)] {
            let mut invalid = ints.clone();
            invalid[at] = value;
            assert!(emit(invalid).contains(".graphics_count = 0"));
        }
    }
    for (at, value) in [(286, 0), (513, 128), (516, 4), (517, 1)] {
        let mut unsupported = convert.clone();
        unsupported[at] = value;
        assert!(emit(unsupported).contains(".graphics_count = 0"));
    }
    let mut texture = compressed.clone();
    texture[286] = 12;
    texture[292] = 30;
    texture[341] = 3;
    texture[349] = 3;
    let sample = [
        0xbe90_047eu32,
        0xbefe_0a7e,
        0x100c_040c,
        0x100e_060d,
        0xf080_0f08,
        0x0040_0806,
        0xbf8c_3f70,
        0xbefe_0410,
        0x5e00_1308,
        0x5e02_170a,
        0xf800_1c0f,
        0xffff_0100,
        0xbf81_0000,
    ];
    texture[196] = (sample.len() * 4) as u8;
    for (chunk, word) in texture[512..].as_chunks_mut::<4>().0.iter_mut().zip(sample) {
        chunk.copy_from_slice(&word.to_le_bytes());
    }
    assert!(emit(texture.clone()).contains(".requirements = 19"));
    let mut volume = texture.clone();
    volume.copy_within(528..564, 532);
    volume[196] += 4;
    volume[528..532].copy_from_slice(&0x7e10_020eu32.to_le_bytes());
    volume[532] = 16;
    assert!(emit(volume.clone()).contains(".requirements = 27"));
    for (at, value) in [(528, 7), (528, 15), (532, 24), (538, 0)] {
        let mut bad = volume.clone();
        bad[at] = value;
        assert!(emit(bad).contains(".graphics_count = 0"));
    }
    for (at, value) in [
        (520, 4),
        (528, 16),
        (534, 1),
        (534, 0),
        (540, 14),
        (544, 0),
        (292, 24),
    ] {
        let mut bad = texture.clone();
        bad[at] = value;
        assert!(emit(bad).contains(".graphics_count = 0"), "{at}");
    }
    let mut live = image.clone();
    live[513] |= 1;
    assert!(!emit(live).contains(".requirements = 4"));
    compressed[528] = 1;
    assert!(emit(compressed).contains(".graphics_count = 0"));
    assert!(!text.contains("0xfeedface,"));
    for (at, byte) in [
        (0, 0xc3),
        (9, 0x0d),
        (14, 0xc3),
        (128, 0),
        (218, 2),
        (196, 8),
        (512, 4),
        (529, 0x1c),
        (532, 4),
        (332, 1),
        (340, 0),
    ] {
        let mut bad = image.clone();
        bad[at] = byte;
        assert!(emit(bad).contains(".graphics = NULL, .graphics_count = 0"));
    }
    assert_eq!(
        snapshot.into_inner().finalize().as_slice(),
        &[
            134, 177, 22, 128, 3, 169, 179, 40, 193, 150, 52, 121, 117, 231, 147, 20, 227, 39, 50,
            222, 194, 156, 131, 29, 237, 0, 112, 36, 242, 153, 112, 132
        ]
    );
}

#[test]
fn bundled_binding_requires_both_names_and_uses_the_relocated_export() {
    use relift_orbis_formats::elf::ET_SCE_DYNAMIC;
    use relift_orbis_formats::synth::{ExportSpec, ImportSpec};

    for ps5 in [false, true] {
        let lib = Program::parse_at(
            &synth::build(&Spec {
                ps5_tags: ps5,
                e_type: ET_SCE_DYNAMIC,
                module: ("provider".into(), 1),
                imports: vec![ImportSpec {
                    library: "dependency_api".into(),
                    library_id: 4,
                    module: "other".into(),
                    module_id: 1,
                    funcs: vec!["unimplemented_dependency".into()],
                }],
                exports: vec![ExportSpec {
                    library: "api".into(),
                    library_id: 3,
                    funcs: vec![("sample".into(), 0)],
                }],
                ..Spec::default()
            }),
            0x20_0000_0000,
        )
        .unwrap();
        for (library, module, binds) in [
            ("api", "provider", true),
            ("different", "provider", false),
            ("api", "other", false),
        ] {
            let mut p = Program::parse(&synth::build(&Spec {
                ps5_tags: ps5,
                imports: vec![ImportSpec {
                    library: library.into(),
                    library_id: 7,
                    module: module.into(),
                    module_id: 9,
                    funcs: vec!["sample".into()],
                }],
                ..Spec::default()
            }))
            .unwrap();
            let slot = usize::try_from(p.imports[0].slot - p.base).unwrap();
            modules::bind(&mut p, &mut [lib.clone()]).unwrap();
            assert_eq!(p.imports.is_empty(), binds);
            let stored = u64::from_le_bytes(p.image[slot..slot + 8].try_into().unwrap());
            assert_eq!(stored, if binds { lib.entry() } else { 0 });
        }
    }
}

fn ps5_data_import(
    name: &str,
    library: &str,
    module: &str,
    kind: u32,
    addend: i64,
) -> (Program, u64) {
    use relift_orbis_formats::{elf::r, synth::ImportSpec};
    let mut p = Program::parse(&synth::build(&Spec {
        ps5_tags: true,
        imports: vec![ImportSpec {
            library: library.into(),
            library_id: 1,
            module: module.into(),
            module_id: 9,
            funcs: vec![name.into()],
        }],
        ..Spec::default()
    }))
    .unwrap();
    let d = p.elf.dynamic.as_mut().unwrap();
    let rel = &mut d.jmprel[0];
    rel.kind = kind;
    rel.addend = addend;
    d.symbols[rel.sym as usize].kind = 1;
    let slot = p.imports[0].slot;
    if kind == r::X86_64_64 {
        p.imports.clear();
    }
    (p, slot)
}

fn ps5_slot(p: &Program, slot: u64) -> u64 {
    let offset = usize::try_from(slot - p.base).unwrap();
    u64::from_le_bytes(p.image[offset..offset + 8].try_into().unwrap())
}

#[test]
fn ps5_main_and_companion_share_the_same_guest_stack_guard_object() {
    use relift_orbis_formats::elf::r;
    let (mut main, main_slot) = ps5_data_import(
        "__stack_chk_guard",
        "libkernel",
        "libkernel",
        r::GLOB_DAT,
        0,
    );
    let (mut other, other_slot) = ps5_data_import(
        "__stack_chk_guard",
        "libkernel",
        "libkernel",
        r::X86_64_64,
        0,
    );
    other.base += 0x1000_0000;
    other.bias += 0x1000_0000;
    let other_slot = other_slot + 0x1000_0000;
    let mut modules = [other];
    let data = modules::bind(&mut main, &mut modules).unwrap();
    let addr = data.guard.unwrap();
    assert_eq!(ps5_slot(&main, main_slot), addr);
    assert_eq!(ps5_slot(&modules[0], other_slot), addr);
    assert!(main.imports.is_empty() && modules[0].imports.is_empty());
    let segs = segments(&main).unwrap();
    let generated = program_c(
        &[&main],
        (&shaders::Shaders::default(), &tls::Tls::default()),
        &Launch::snapshot(main.ps5, "sample".into(), None).unwrap(),
        (&segs, &data),
        &[],
        (&[], false),
    )
    .unwrap();
    assert!(generated.contains(&format!(".stack_guard = {addr:#x}ull")));
    assert!(generated.contains(&format!(
        "{{ {addr:#x}ull, {PAGE:#x}ull, NULL, 0ull, RL_ORBIS_PROT_READ }}"
    )));
}

#[test]
fn ps5_guard_import_rejects_a_function_type() {
    use relift_orbis_formats::elf::r;
    for kind in [r::GLOB_DAT, r::X86_64_64] {
        let (mut p, _) = ps5_data_import("__stack_chk_guard", "libkernel", "libkernel", kind, 0);
        let d = p.elf.dynamic.as_mut().unwrap();
        d.symbols[d.jmprel[0].sym as usize].kind = 2;
        let reason = modules::bind(&mut p, &mut []).unwrap_err().to_string();
        assert!(
            reason.contains("__stack_chk_guard") && reason.contains("STT_OBJECT"),
            "{reason}"
        );
    }
}

#[test]
fn ps5_progname_import_gets_guest_pointer_storage() {
    use relift_orbis_formats::elf::r;
    let (mut p, slot) = ps5_data_import("__progname", "libkernel", "libkernel", r::GLOB_DAT, 0);
    let data = modules::bind(&mut p, &mut []).unwrap();
    assert_eq!(ps5_slot(&p, slot), data.progname.unwrap());
    assert!(p.imports.is_empty());
}

#[test]
fn ps5_unresolved_objects_get_distinct_nonzero_addresses() {
    use relift_orbis_formats::elf::r;
    let (mut main, a) = ps5_data_import("missing_alpha", "api", "absent", r::GLOB_DAT, 0);
    let (mut other, b) = ps5_data_import("missing_beta", "api", "absent", r::X86_64_64, 0);
    other.base += 0x1000_0000;
    other.bias += 0x1000_0000;
    let mut modules = [other];
    let data = modules::bind(&mut main, &mut modules).unwrap();
    let a = ps5_slot(&main, a);
    let b = ps5_slot(&modules[0], b + 0x1000_0000);
    assert!(a != 0 && b != 0 && a != b);
    assert_eq!(
        data.missing
            .iter()
            .map(|(addr, _, _)| *addr)
            .collect::<std::collections::BTreeSet<_>>(),
        std::collections::BTreeSet::from([a, b])
    );
    let text = program_c(
        &[&main],
        (&shaders::Shaders::default(), &tls::Tls::default()),
        &Launch::snapshot(main.ps5, "sample".into(), None).unwrap(),
        (&segments(&main).unwrap(), &data),
        &[],
        (&[], false),
    )
    .unwrap();
    assert!(text.contains(".missing_data = missing_data, .missing_data_count = 2"));
    assert!(main.imports.is_empty() && modules[0].imports.is_empty());
}

#[test]
fn ps5_missing_object_keeps_signed_addends_inside_its_full_reserved_extent() {
    use relift_orbis_formats::elf::r;
    let (mut a, a_slot) = ps5_data_import("missing_alpha", "api", "absent", r::X86_64_64, -8);
    let (mut b, b_slot) = ps5_data_import("missing_alpha", "api", "absent", r::X86_64_64, 0x100);
    let large = 2 * PAGE;
    let d = a.elf.dynamic.as_mut().unwrap();
    d.symbols[d.jmprel[0].sym as usize].size = large;
    b.base += 0x1000_0000;
    b.bias += 0x1000_0000;
    let mut companions = [b];
    let data = modules::bind(&mut a, &mut companions).unwrap();
    let low = ps5_slot(&a, a_slot);
    let high = ps5_slot(&companions[0], b_slot + 0x1000_0000);
    assert_eq!(high.checked_sub(low), Some(0x108));
    assert_eq!(data.missing.len(), 1);
    let (start, span, _) = &data.missing[0];
    assert!(low >= *start && low + 8 + large <= *start + *span && high < *start + *span);
}

#[test]
fn ps5_rejects_overlapping_object_and_function_relocations() {
    use relift_orbis_formats::elf::r;
    let (mut p, _) = ps5_data_import(
        "__stack_chk_guard",
        "libkernel",
        "libkernel",
        r::GLOB_DAT,
        0,
    );
    let d = p.elf.dynamic.as_mut().unwrap();
    let mut rel = d.jmprel[0];
    let mut func = d.symbols[rel.sym as usize].clone();
    func.kind = 2;
    rel.kind = r::JUMP_SLOT;
    rel.sym = u32::try_from(d.symbols.len()).unwrap();
    d.symbols.push(func);
    d.jmprel.push(rel);
    for delta in [0, 4] {
        let mut candidate = p.clone();
        candidate.elf.dynamic.as_mut().unwrap().jmprel[1].offset += delta;
        let error = modules::bind(&mut candidate, &mut [])
            .unwrap_err()
            .to_string();
        assert!(error.contains("conflicting PS5 data relocation"), "{error}");
    }
}

#[test]
fn ps5_object_import_uses_typed_provider_size_and_abs64_addend() {
    use relift_orbis_formats::{
        elf::{ET_SCE_DYNAMIC, r},
        synth::ExportSpec,
    };
    let mut provider = Program::parse_at(
        &synth::build(&Spec {
            ps5_tags: true,
            e_type: ET_SCE_DYNAMIC,
            module: ("provider".into(), 1),
            code: vec![0; 32],
            exports: vec![ExportSpec {
                library: "api".into(),
                library_id: 3,
                funcs: vec![("sample_object".into(), 8)],
            }],
            ..Spec::default()
        }),
        0x20_0000_0000,
    )
    .unwrap();
    let sym = provider
        .elf
        .dynamic
        .as_mut()
        .unwrap()
        .symbols
        .iter_mut()
        .find(|s| s.nid.is_some())
        .unwrap();
    sym.kind = 1;
    sym.size = 8;
    for (kind, addend, expected) in [(r::GLOB_DAT, 3, 8), (r::X86_64_64, 3, 11)] {
        let (mut p, slot) = ps5_data_import("sample_object", "api", "provider", kind, addend);
        modules::bind(&mut p, &mut [provider.clone()]).unwrap();
        assert_eq!(ps5_slot(&p, slot), provider.entry() + expected);
        assert!(p.imports.is_empty());
    }

    let (mut p, _) = ps5_data_import("sample_object", "api", "provider", r::GLOB_DAT, 0);
    let d = p.elf.dynamic.as_mut().unwrap();
    d.symbols[d.jmprel[0].sym as usize].size = 9;
    let reason = modules::bind(&mut p, &mut [provider])
        .unwrap_err()
        .to_string();
    assert!(reason.contains("size"), "{reason}");
}

#[test]
fn the_header_excludes_linux_x64() {
    let mut bytes = synth::build(&Spec::default());
    assert!(recognizes(&bytes));
    bytes[16..18].copy_from_slice(&2u16.to_le_bytes());
    assert!(!recognizes(&bytes));
}
