use std::fs;
use std::path::Path;

use relift_nds_formats::synth::{self, DsiSpec, Spec};
use relift_nds_stage::is_rom;

#[test]
fn detects_raw_dsiware_but_not_unrelated_app_or_truncated_srl() {
    let dir =
        Path::new(env!("CARGO_TARGET_TMPDIR")).join(format!("nds-srl-{}", std::process::id()));
    fs::create_dir_all(&dir).unwrap();
    let detect = |name, bytes| {
        let path = dir.join(name);
        relift_cache::write_if_changed(&path, bytes).unwrap();
        let recognized = is_rom(&path);
        fs::remove_file(path).unwrap();
        recognized
    };
    let srl = synth::rom(&Spec {
        dsi: Some(DsiSpec {
            unit_code: 3,
            ..Default::default()
        }),
        ..Default::default()
    });
    let plain = synth::rom(&Spec::default());
    let cart = synth::rom(&Spec {
        dsi: Some(DsiSpec {
            title_id: 0x0003_0000_4153_594E,
            ..Default::default()
        }),
        ..Default::default()
    });
    let mut invalid = srl.clone();
    invalid[0x15e] ^= 1;
    let found = [
        detect("00000001.app", srl.as_slice()),
        detect("title.SRL", srl.as_slice()),
        detect("title.bin", srl.as_slice()),
        detect("simulator.app", plain.as_slice()),
        detect("enhanced.app", cart.as_slice()),
        detect("truncated.srl", &srl[..0xfff]),
        detect("invalid.app", invalid.as_slice()),
        detect("plain.nds", plain.as_slice()),
    ];
    fs::remove_dir(dir).unwrap();
    assert_eq!(found, [true, true, false, false, false, false, false, true]);
}

#[test]
fn tmd_selects_the_matching_cleartext_boot_content_by_index() {
    let dir =
        Path::new(env!("CARGO_TARGET_TMPDIR")).join(format!("nds-tmd-{}", std::process::id()));
    let content = dir.join("title/00030004/4153594e/content");
    fs::create_dir_all(&content).unwrap();
    let srl = synth::rom(&Spec {
        dsi: Some(DsiSpec {
            unit_code: 3,
            ..Default::default()
        }),
        ..Default::default()
    });
    let app = content.join("00000042.app");
    let path = content.join("title.tmd");
    relift_cache::write_if_changed(&app, &srl).unwrap();
    let mut tmd = vec![0; 0x1E4 + 2 * 0x24];
    tmd[..4].copy_from_slice(&0x0001_0001u32.to_be_bytes());
    tmd[0x18C..0x194].copy_from_slice(&0x0003_0004_4153_594Eu64.to_be_bytes());
    tmd[0x1DE..0x1E0].copy_from_slice(&2u16.to_be_bytes());
    tmd[0x1E0..0x1E2].copy_from_slice(&5u16.to_be_bytes());
    for (record, id, index) in [(0x1E4, 33u32, 1u16), (0x208, 0x42, 5)] {
        tmd[record..record + 4].copy_from_slice(&id.to_be_bytes());
        tmd[record + 4..record + 6].copy_from_slice(&index.to_be_bytes());
        tmd[record + 6..record + 8].copy_from_slice(&1u16.to_be_bytes());
        tmd[record + 8..record + 16].copy_from_slice(&(srl.len() as u64).to_be_bytes());
    }
    let mut found = Vec::new();
    relift_cache::write_if_changed(&path, &tmd).unwrap();
    found.push(is_rom(&path));
    for (offset, value) in [(0x1E1, 1), (0x193, 0), (0x20D, 1), (0x217, 1)] {
        let mut bad = tmd.clone();
        bad[offset] = value;
        relift_cache::write_if_changed(&path, &bad).unwrap();
        found.push(is_rom(&path));
    }
    relift_cache::write_if_changed(&path, &tmd[..tmd.len() - 1]).unwrap();
    found.push(is_rom(&path));
    fs::remove_file(app).unwrap();
    relift_cache::write_if_changed(&path, &tmd).unwrap();
    found.push(is_rom(&path));
    fs::remove_dir_all(dir).unwrap();
    assert_eq!(found, [true, false, false, false, false, false, false]);
}
