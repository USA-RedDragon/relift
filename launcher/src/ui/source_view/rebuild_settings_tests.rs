use super::*;
use std::{fs, os::unix::fs::PermissionsExt, path::Path};

struct Fixture {
    _dir: tempfile::TempDir,
    project: PathBuf,
    cli: PathBuf,
    components: crate::Manager,
}

impl Fixture {
    fn new() -> Self {
        let dir = tempfile::tempdir().unwrap();
        let root = dir.path().canonicalize().unwrap();
        let project = root.join("different-project-name");
        let rom = root.join("selected.nds");
        let cli = root.join("fixture-cli");
        fs::create_dir(&project).unwrap();
        crate::fixture_file(project.join("relift.toml"), "[game]\nguest='nds'\nrom='cart.nds'\nrom_sha256='ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad'\n[[mods.bundled]]\nname='probe'\nsource='probe.c'\n").unwrap();
        crate::fixture_file(project.join("probe.c"), "int probe(void) { return 1; }\n").unwrap();
        crate::fixture_file(&rom, b"abc").unwrap();
        crate::fixture_file(
            &cli,
            br#"#!/bin/sh
case "$2" in
    --json)
        extra=
        if [ ! -f "$0.without-android" ]; then extra=',{"id":"android-arm64","os":"Android","arch":"ARM64"}'; fi
        printf '{"properties":{"package":{"properties":{"appimage":{"default":"always"}}}},"x-relift-targets":[{"id":"host","os":"Linux","arch":"x86-64"}%s],"x-relift-build-types":{"nds":{"title":"Build type","type":"string","default":"release","enum":["release","dev"],"x-relift-launcher":"settings"}}}\n' "$extra"
        ;;
    --resources)
        printf '%s\n' "$@" > resource-args
        case "$3" in
          host) logs='"build/host/compile.jsonl"' ;;
          android-arm64,host) logs='"build/android-arm64/compile.jsonl","build/host/compile.jsonl"' ;;
          *) exit 1 ;;
        esac
        if [ -f resource-limits ]; then read -r bytes cpus < resource-limits; else bytes=8589934592; cpus=8; fi
        printf '{"appimage_supported":true,"available_bytes":%s,"cpus":%s,"jobs":%s,"job_bytes":1073741824,"logs":[%s],"tools":{"AppImage tool":false,"AppImage runtime":false}}\n' "$bytes" "$cpus" "$cpus" "$logs"
        ;;
    list) set -- $(cksum probe.c); printf '{"bundled":[{"name":"probe","hash":"%s"}]}\n' "$1" ;;
    *) exit 1 ;;
esac
"#,
        )
        .unwrap();
        fs::set_permissions(&cli, fs::Permissions::from_mode(0o700)).unwrap();
        Self {
            _dir: dir,
            project,
            cli,
            components: crate::Manager::default(),
        }
    }

    fn first_build(
        &self,
        targets: &[&str],
        development: bool,
        appimage: bool,
        custom: bool,
    ) -> SourceView {
        let mut view = SourceView {
            relift: Some(self.cli.clone()),
            ..Default::default()
        };
        view.select(self.project.clone());
        view.pick_original(self.project.parent().unwrap().join("selected.nds"));
        view.original.as_mut().unwrap().finish_check();
        let (path, info) = view.selection.as_ref().unwrap();
        let mut settings = SourceView::existing_settings(&self.cli, path, info).unwrap();
        settings.select_test_build(targets, development);
        settings
            .values
            .insert("package.appimage".into(), package(appimage).into());
        if custom {
            settings.resource_defaults = Some((7, 6));
        }
        view.settings = Some(Ok(settings));
        view.review_project(&self.components);
        let review = view.review.as_ref().unwrap();
        assert_eq!(review.error, None);
        assert_eq!(
            review.request.host_dir.as_deref(),
            Some(Path::new("build/host"))
        );
        crate::rebuild::Receipt::capture_with_originals(
            &self.cli,
            &self.project,
            review.request.inputs.clone().unwrap(),
            &review.request.originals,
        )
        .unwrap()
        .publish(&self.project)
        .unwrap();
        view
    }

    fn reopen(&self, bundled: bool) -> SourceView {
        let receipt = crate::rebuild::load(&self.project).unwrap().unwrap();
        let reason = if bundled {
            crate::fixture_file(
                self.project.join("probe.c"),
                "int probe(void) { return 2; }\n",
            )
            .unwrap();
            "Bundled mods changed"
        } else {
            let path = self.project.join("relift.toml");
            crate::fixture_file(&path, fs::read_to_string(&path).unwrap() + "\n").unwrap();
            "Game updated"
        };
        let reasons = receipt.reasons(&self.cli, &self.project, None).unwrap();
        assert_eq!(reasons, [reason]);
        let mut view = SourceView::existing(
            &self.cli,
            &self.project,
            &QueueEvent::Rebuild(String::new()),
            &self.components,
            None,
        );
        view.reasons = reasons;
        view.original.as_mut().unwrap().finish_check();
        let mut launcher = Launcher {
            source: Some(view),
            relift: Some(self.cli.clone()),
            ..Default::default()
        };
        let _ = crate::test_frame(&Context::default(), egui::RawInput::default(), |ui| {
            launcher.show(ui, &(), &mut crate::queue::Recorder::default());
        });
        let view = launcher.source.unwrap();
        assert!(view.library_rebuild_review());
        view
    }

    fn probe_args(&self) -> String {
        fs::read_to_string(self.project.join("resource-args")).unwrap()
    }
}

fn package(appimage: bool) -> &'static str {
    if appimage {
        "always"
    } else {
        "never"
    }
}

fn compare_rebuild(
    targets: &[&str],
    development: bool,
    appimage: bool,
    custom: bool,
    bundled: bool,
) {
    let fx = Fixture::new();
    let first = fx.first_build(targets, development, appimage, custom);
    let first_probe = fx.probe_args();
    let first = first.review.unwrap();
    let rebuilt = fx.reopen(bundled);
    let settings = rebuilt.settings.as_ref().unwrap().as_ref().unwrap();
    let resources = rebuilt.resources.as_ref().unwrap().as_ref().unwrap();
    let review = rebuilt.review.unwrap();
    assert_eq!(review.request.project, first.request.project);
    assert_eq!(settings.target_ids().collect::<Vec<_>>(), targets);
    assert_eq!(settings.development(), development);
    assert_eq!(settings.appimage(), appimage);
    if custom {
        assert_eq!(resources.budget_gib(), 7);
        assert_eq!(resources.jobs(), 6);
    }
    assert_eq!(review.missing, first.missing);
    assert_eq!(fx.probe_args(), first_probe);
    assert_eq!(review.request.commands, first.request.commands);
}

#[test]
fn rebuild_keeps_executable_only_after_bundled_mod_changes() {
    compare_rebuild(&["host"], false, false, false, true);
}

#[test]
fn rebuild_keeps_appimage_after_source_changes() {
    compare_rebuild(&["host"], false, true, false, false);
}

#[test]
fn rebuild_keeps_target_ids_and_order_after_source_changes() {
    compare_rebuild(&["android-arm64", "host"], false, true, false, false);
}

#[test]
fn rebuild_skips_a_removed_target_without_dropping_the_host_build() {
    let fx = Fixture::new();
    let first = fx.first_build(&["android-arm64", "host"], true, false, false);
    crate::fixture_file(fx.cli.with_extension("without-android"), b"").unwrap();
    let rebuilt = fx.reopen(true);
    let settings = rebuilt.settings.unwrap().unwrap();
    assert_eq!(settings.target_ids().collect::<Vec<_>>(), ["host"]);
    assert_eq!(
        rebuilt.review.unwrap().request.commands,
        first.review.unwrap().request.commands[1..]
    );
}

#[test]
fn bulk_runtime_updates_do_not_submit_the_saved_cross_targets() {
    let fx = Fixture::new();
    let installed = fx
        .project
        .parent()
        .unwrap()
        .join("runtime-nds-linux-x64/1.1.0");
    fs::create_dir_all(installed.join("runtime/core")).unwrap();
    crate::fixture_file(installed.join("runtime/core/core.h"), b"header").unwrap();
    crate::fixture_file(
        installed.join("component.json"),
        br#"{"kind":"runtime","title":"Nintendo DS","size":6}"#,
    )
    .unwrap();
    let mut components = crate::Manager::new(
        fx.project.parent().map(Path::to_owned),
        None,
        std::sync::Arc::new(crate::FileTransport),
    );
    components.set_host("linux-x64");
    let change = updates::RuntimeChange {
        guest: "nds".into(),
        from: None,
        to: "1.1.0".into(),
    };
    let update = || {
        SourceView::runtime_update_request(
            &fx.cli,
            &fx.project,
            "fixture",
            &change,
            &crate::rebuild::OriginalScan::default(),
            &components,
        )
    };
    fx.first_build(&["host"], true, false, false);
    let host = update().unwrap();
    assert_eq!(host.commands.len(), 1);
    assert!(host.commands[0].iter().any(|arg| arg == "--dev"));
    fx.first_build(&["android-arm64", "host"], true, false, false);
    assert!(matches!(update(), Err(reason) if reason == "Review rebuild"));
}

#[test]
fn rebuild_keeps_development_after_source_changes() {
    compare_rebuild(&["host"], true, true, false, false);
}

#[test]
fn rebuild_keeps_manually_chosen_ram_budget_and_cpu_limit() {
    compare_rebuild(&["host"], false, true, true, false);
}

#[test]
fn rebuild_caps_saved_ram_and_cpu_to_the_current_probe() {
    let fx = Fixture::new();
    fx.first_build(&["host"], false, true, true);
    crate::fixture_file(fx.project.join("resource-limits"), b"4294967296 3\n").unwrap();
    let rebuilt = fx.reopen(false);
    let resources = rebuilt.resources.unwrap().unwrap();
    assert_eq!(resources.budget_gib(), 4);
    assert_eq!(resources.jobs(), 3);
    assert!(rebuilt.review.unwrap().request.commands[0]
        .windows(2)
        .any(|pair| pair == ["--jobs", "3"]));
}

#[test]
fn changing_the_package_in_build_settings_overrides_the_previous_build() {
    let fx = Fixture::new();
    fx.first_build(&["host"], false, false, false);
    let mut rebuilt = fx.reopen(true);
    rebuilt.review = None;
    rebuilt.resources = None;
    let settings = rebuilt.settings.as_mut().unwrap().as_mut().unwrap();
    assert!(!settings.appimage());
    settings
        .values
        .insert("package.appimage".into(), "always".into());
    rebuilt.review_project(&fx.components);
    let review = rebuilt.review.unwrap();
    assert!(review.missing.iter().any(|name| name == "AppImage runtime"));
    assert!(review.request.commands[0]
        .windows(2)
        .any(|pair| pair == ["--package.appimage", "always"]));
    assert!(fx.probe_args().ends_with("--package.appimage\nalways\n"));
    assert!(!fx.reopen(true).settings.unwrap().unwrap().appimage());
}
