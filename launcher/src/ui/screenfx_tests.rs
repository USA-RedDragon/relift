use super::*;
use crate::components::{Tool, SCREENFX_HOSTS};
use crate::downloads::FileTransport;
use crate::manager::tests::settle;
use crate::releases::testing::entry;
use egui::{Event, FullOutput, PointerButton, Pos2, RawInput, Shape};
use serde_json::json;
use std::{path::Path, sync::Arc};

fn fixture(root: &Path) -> Manager {
    let tool = Tool::ScreenFx;
    let version = include_str!("../../../gpus/screenfx/RELEASE").trim();
    let tag = format!("toolchain-{}-v{version}", tool.slug());
    std::fs::create_dir(root.join(&tag)).unwrap();
    let basename = tool.rust_archive().unwrap().0;
    let archive = b"!<arch>\n";
    let alternate = format!(
        "!<arch>\n{:<16}{:<12}{:<6}{:<6}{:<8}{:<10}`\nHOST",
        "fixture/", 0, 0, 0, "100644", 4
    );
    let compress = |archive: &[u8]| {
        let mut header = tar::Header::new_ustar();
        header.set_size(archive.len() as u64);
        header.set_mode(0o644);
        header.set_cksum();
        let mut tar = tar::Builder::new(Vec::new());
        tar.append_data(&mut header, basename, archive).unwrap();
        zstd::encode_all(tar.into_inner().unwrap().as_slice(), 1).unwrap()
    };
    let compressed = compress(archive);
    let other_compressed = compress(alternate.as_bytes());
    assert_ne!(compressed.len(), other_compressed.len());
    let mut files = Vec::new();
    let mut write_asset = |name: String, data: &[u8]| {
        let path = format!("{tag}/{name}");
        let size = data.len() as u64;
        let sha256 = crate::toolchain::hex(data);
        crate::fixture_file(root.join(&path), data).unwrap();
        let row = json!({"name": name, "size": size, "sha256": sha256,
            "urls": [path, format!("https://screenfx.invalid/{path}")]});
        files.push((name, size, sha256));
        row
    };
    let mut pins = serde_json::Map::new();
    let assets: Vec<_> = SCREENFX_HOSTS
        .into_iter()
        .map(|(host, target)| {
            let (package, payload) = if host == "linux-x64" {
                (&compressed, archive.as_slice())
            } else {
                (&other_compressed, alternate.as_bytes())
            };
            let mut asset = write_asset(tool.asset(host).unwrap(), package);
            asset["host"] = host.into();
            asset["target"] = target.into();
            pins.insert(
                host.into(),
                json!({"relift_tag": tag, "target": target, "features": [],
                "archive": basename, "sha256": crate::toolchain::hex(payload)}),
            );
            asset
        })
        .collect();
    let release_notice = write_asset("rustlib-screenfx-LICENSE.txt".into(), b"fixture notice");
    let manifest = json!({
        "schema": 1, "component": "toolchain", "tag": tag, "version": version,
        "targets": SCREENFX_HOSTS.map(|(_, target)| target), "rustlibs": pins,
        "assets": assets, "sidecars": [release_notice]
    })
    .to_string();
    let listed: Vec<_> = files
        .iter()
        .map(|(name, size, hash)| (name.as_str(), *size, hash.as_str()))
        .collect();
    crate::fixture_file(root.join(&tag).join("manifest.json"), &manifest).unwrap();
    let index = root.join("releases.json");
    crate::fixture_file(
        &index,
        json!([entry(&tag, &format!("{tag}/"), &listed, &manifest)]).to_string(),
    )
    .unwrap();
    let mut mgr = Manager::new(
        Some(root.join("installed")),
        index.to_str(),
        Arc::new(FileTransport),
    );
    mgr.set_host("linux-x64");
    assert!(mgr.catalog().is_ok(), "{:?}", mgr.catalog().err());
    assert_eq!(
        mgr.tool_offer(tool).expect("native offer").size,
        compressed.len() as u64
    );
    mgr.set_host("linux-arm64");
    assert_eq!(
        mgr.tool_offer(tool).expect("other host offer").size,
        other_compressed.len() as u64
    );
    mgr.set_host("linux-x64");
    mgr
}

fn label(output: &FullOutput, text: &str) -> Pos2 {
    output
        .shapes
        .iter()
        .find_map(|shape| match &shape.shape {
            Shape::Text(s) if s.galley.text() == text => {
                let bounds = s.visual_bounding_rect();
                assert!(shape.clip_rect.contains_rect(bounds), "{text} was clipped");
                Some(bounds.center())
            }
            _ => None,
        })
        .unwrap_or_else(|| panic!("{text} did not paint"))
}

#[test]
fn screenfx_is_opt_in_until_download_is_clicked() {
    for (width, height, host) in [(1280., 800., "linux-x64"), (390., 844., "linux-arm64")] {
        let tmp = tempfile::tempdir().unwrap();
        let mut mgr = fixture(tmp.path());
        mgr.set_host(host);
        let size = bytes(mgr.tool_offer(Tool::ScreenFx).unwrap().size);
        let ctx = egui::Context::default();
        crate::ui::install_fonts_from(&ctx, None);
        let paint = |mgr: &mut Manager, events| {
            let rect = Rect::from_min_size(Pos2::ZERO, vec2(width, height));
            crate::test_frame(
                &ctx,
                RawInput {
                    screen_rect: Some(rect),
                    events,
                    ..Default::default()
                },
                |ui| {
                    get(ui, rect, width == 390., mgr, &mut None);
                },
            )
        };
        let click = |mgr: &mut Manager, at| {
            for pressed in [true, false] {
                paint(
                    mgr,
                    vec![
                        Event::PointerMoved(at),
                        Event::PointerButton {
                            pos: at,
                            button: PointerButton::Primary,
                            pressed,
                            modifiers: Default::default(),
                        },
                    ],
                );
            }
            paint(mgr, vec![])
        };
        paint(&mut mgr, vec![]);
        let view = paint(&mut mgr, vec![]);
        label(&view, "Optional");
        label(&view, "Not installed");
        label(&view, "Nothing new to download.");
        let view = click(&mut mgr, label(&view, "Select everything"));
        label(&view, "Nothing new to download.");
        click(&mut mgr, label(&view, "Download"));
        assert!(
            mgr.views().is_empty(),
            "bulk selection or unchecked Download queued ScreenFX"
        );

        let view = click(&mut mgr, label(&view, "ScreenFX"));
        label(&view, "ScreenFX selected.");
        label(&view, &size);
        assert!(
            mgr.views().is_empty(),
            "checking ScreenFX queued a download"
        );
        let view = click(&mut mgr, label(&view, "ScreenFX"));
        label(&view, "Nothing new to download.");
        click(&mut mgr, label(&view, "Download"));
        assert!(
            mgr.views().is_empty(),
            "clearing ScreenFX did not revoke selection"
        );

        let view = click(&mut mgr, label(&view, "ScreenFX"));
        click(&mut mgr, label(&view, "Download"));
        assert_eq!(
            mgr.views().len(),
            1,
            "explicit Download did not queue ScreenFX"
        );
        settle(&mut mgr);
        let library = mgr
            .verified_tool(Tool::ScreenFx)
            .expect("ScreenFX not verified after install");
        assert_eq!(
            std::fs::read(library.with_file_name("LICENSE")).unwrap(),
            b"fixture notice"
        );
        let view = paint(&mut mgr, vec![]);
        label(&view, "Installed");
    }
}
