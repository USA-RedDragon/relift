use relift_3ds::{
    dsp::{Upload, components as general_components, components_with_handshake},
    program::sha256_hex,
};
use relift_3ds_formats::synth::{self, NcchSpec, X3dsxSpec};
use std::collections::BTreeMap;
#[path = "dsp/upload.rs"]
mod fixture;
use fixture::upload;

fn components(file: &[u8]) -> Result<BTreeMap<String, Upload>, String> {
    components_with_handshake(file, |_| false)
}

#[test]
fn selector_cannot_admit_an_executable_stop_or_disqualify_an_operand() {
    use relift_3ds::dsp::components_with_handshake;
    for (code, supported) in [
        ([0x0000, 0x0020, 0x0000], false),
        ([0x0037, 0x0020, 0x57f0], true),
        ([0x4180, 0x0002, 0x0020], false),
    ] {
        let bytes = fixture::autonomous(&code);
        let file = synth::ncch(&NcchSpec {
            romfs: vec![("reachable".into(), bytes)],
            ..Default::default()
        });
        let images = components_with_handshake(&file, |_| true).unwrap();
        let image = images.values().next().unwrap();
        assert_eq!(image.program.is_some(), supported);
        if supported {
            assert!(image.program.as_ref().unwrap().stops.contains_key(&1));
        } else {
            assert!(image.reason.as_ref().unwrap().contains("teak."));
        }
    }
}

#[test]
fn general_aot_image_retains_reached_stop_candidates() {
    for (words, stop_word) in [([0x0400, 0x0020, 0x57f0], 1), ([0x0037, 0x0020, 0x57f0], 1)] {
        let mut bytes = fixture::autonomous(&words);
        bytes[0x10f] = 0;
        let file = synth::ncch(&NcchSpec {
            romfs: vec![("aot".into(), bytes)],
            ..Default::default()
        });
        let images = general_components(&file).unwrap();
        let upload = images.values().next().unwrap();
        let image = upload
            .program
            .as_ref()
            .expect("general AOT image was refused before its first instruction");
        assert_eq!(image.stops[&stop_word], "teak.trap");
        assert!(image.table.contains("teak.trap"));
    }
}

#[test]
fn unsupported_reset_word_keeps_its_address() {
    let mut bytes = fixture::autonomous(&[0x4180]);
    bytes[0x10f] = 0;
    let file = synth::ncch(&NcchSpec {
        romfs: vec![("short".into(), bytes)],
        ..Default::default()
    });
    let images = components(&file).unwrap();
    let image = images.values().next().unwrap();
    assert!(image.program.is_none());
    assert_eq!(
        image.reason.as_deref(),
        Some("teak.image.no-entry: teak.fetch.extension at DSP word 0x0")
    );
}

#[test]
fn all_static_successors_must_be_lifted() {
    for (code, missing) in [
        (&[0x4180, 4][..], Some(4)),
        (&[0x41c0, 0x20, 0x57f0], Some(0x20)),
        (&[0x0000], Some(1)),
        (&[0x4181, 0], Some(2)),
        (&[0x5020], Some(3)),
        (&[0x1020, 0x57f0], Some(3)),
        (&[0x4180, 2, 0x57f0], None),
    ] {
        let mut bytes = fixture::autonomous(code);
        bytes[0x10f] = 0;
        let file = synth::ncch(&NcchSpec {
            romfs: vec![("raw".into(), bytes)],
            ..Default::default()
        });
        let images = components(&file).unwrap();
        let image = images.values().next().unwrap();
        assert_eq!(image.program.is_none(), missing.is_some(), "{code:x?}");
        if let Some(pc) = missing {
            assert_eq!(
                image.reason,
                Some(format!("teak.image.missing at DSP word {pc:#x}"))
            );
        }
    }
}

#[test]
fn a_gap_before_another_segment_is_not_an_exit() {
    use sha2::{Digest, Sha256};
    let mut bytes = fixture::standard(0);
    bytes[0x154..0x158].copy_from_slice(&4_u32.to_le_bytes());
    bytes[0x15f] = 0;
    bytes[0x304..0x306].copy_from_slice(&0x57f0_u16.to_le_bytes());
    let digest = Sha256::digest(&bytes[0x304..]);
    bytes[0x160..0x180].copy_from_slice(&digest);
    let file = synth::ncch(&NcchSpec {
        romfs: vec![("gap".into(), bytes)],
        ..Default::default()
    });
    let images = components(&file).unwrap();
    let image = images.values().next().unwrap();
    assert!(image.program.is_none());
    assert_eq!(
        image.reason.as_deref(),
        Some("teak.image.missing at DSP word 0x2")
    );
}

#[test]
fn normal_build_selects_only_verified_code_only_streams() {
    let code = fixture::stream();
    let file = synth::ncch(&NcchSpec {
        romfs: vec![
            ("stream".into(), fixture::autonomous(&code)),
            ("standard".into(), fixture::standard(1)),
        ],
        ..Default::default()
    });
    let images = components(&file).unwrap();
    assert_eq!(images.len(), 2);
    let image = &images[&sha256_hex(&fixture::autonomous(&code))];
    assert!(image.program.is_some());
    assert_eq!(image.emit().undefined, 0);
    assert!(images[&sha256_hex(&fixture::standard(1))].program.is_none());
}

fn accepted(bytes: Vec<u8>) -> bool {
    let file = synth::ncch(&NcchSpec {
        romfs: vec![("stream".into(), bytes)],
        ..Default::default()
    });
    let images = components(&file).unwrap();
    images.values().next().unwrap().program.is_some()
}

fn refused(bytes: Vec<u8>, expected: &str) {
    let file = synth::ncch(&NcchSpec {
        romfs: vec![("refused".into(), bytes)],
        ..Default::default()
    });
    let images = components(&file).unwrap();
    let image = images.values().next().unwrap();
    assert!(image.program.is_none());
    let reason = image.reason.as_deref().unwrap();
    assert!(reason.starts_with(expected), "{reason} != {expected}");
    let registry = relift_3ds::dsp::registry(&images);
    assert!(registry.contains(&format!("NULL, \"{reason}\"")));
}

#[test]
fn bad_uploads_keep_their_load_refusal() {
    for offset in [0x306_u32, u32::MAX] {
        let mut file = fixture::standard(1);
        file[0x150..0x154].copy_from_slice(&offset.to_le_bytes());
        refused(file, "DSP1 segment source bounds");
    }
    for (start, expected) in [
        (19_u32, "DSP1 overlapping segments"),
        (u32::MAX, "DSP1 segment type or bounds"),
    ] {
        let mut file = fixture::split_stream();
        file[0x124..0x128].copy_from_slice(&start.to_le_bytes());
        refused(file, expected);
    }
}

#[test]
fn split_program_uses_destination_order_and_resets_only_required_pages() {
    let mut file = fixture::split_stream();
    assert!(accepted(file.clone()));
    file[0x109] = 0;
    refused(file.clone(), "DSP1 unmapped pipe or stack page");
    file[0x109] = 255;
    file[0x124] += 1;
    refused(file, "teak.image.missing at DSP word 0x14");
    for code in [fixture::calls(), fixture::interrupt()] {
        let mut file = fixture::autonomous(&code);
        file[0x109] = 1;
        assert!(!accepted(file.clone()));
        file[0x109] = 9;
        assert!(accepted(file));
    }
}

#[test]
fn special_segment_requires_mapped_pages_disjoint_from_pipe_and_stack() {
    for (dest, mask, ok) in [
        (0, 255, false),
        (0x3fff, 1, false),
        (0x3fff, 3, true),
        (0xfef6, 255, false),
    ] {
        let mut file = fixture::autonomous(&fixture::stream());
        file[0x109] = mask;
        file[0x10d] = 2;
        file[0x10f] = 3;
        file[0x110..0x114].copy_from_slice(&u32::to_le_bytes(dest));
        file[0x114..0x118].copy_from_slice(&0x214u32.to_le_bytes());
        if ok {
            assert!(accepted(file));
        } else {
            refused(
                file,
                "DSP1 special segment overlaps reserved or unmapped data",
            );
        }
    }
}

#[test]
fn event_readback_requires_matching_bounded_software_pulses() {
    let code = fixture::event_stream();
    assert!(accepted(fixture::autonomous(&code)));
    for (i, word, reason) in [
        (19, 0x0502, "DSP1 timer reaches interrupt"),
        (22, 0x0604, "DSP1 timer requires visible event mode"),
        (25, 0x7d32, "DSP1 timer requires matching readback"),
        (27, 0x6d38, "DSP1 timer requires matching readback"),
        (28, 0x0480, "DSP1 timer requires matching readback"),
        (30, 0x7dc8, "DSP1 timer readback must feed audio"),
    ] {
        let mut invalid = code.clone();
        invalid[i] = word;
        refused(fixture::autonomous(&invalid), reason);
    }
}

#[test]
fn signed_pcm_immediates_are_operands_and_only_feed_a_bounded_frame() {
    let code = fixture::signed_pcm_stream();
    let mut file = fixture::autonomous(&code);
    file[0x109] = 1;
    assert!(accepted(file), "signed PCM stream was not admitted");

    for (i, word) in [(20, 0x0c80), (21, 0x7dc8), (20, 0x0d7f)] {
        let mut invalid = code.clone();
        invalid[i] = word;
        assert!(!accepted(fixture::autonomous(&invalid)), "{i}: {word:#06x}");
    }
    let mut wrong_page = code.clone();
    wrong_page.insert(18, 0x0480);
    assert!(!accepted(fixture::autonomous(&wrong_page)));
    let mut real_call = fixture::autonomous(&fixture::calls());
    real_call[0x109] = 1;
    refused(real_call, "DSP1 unmapped pipe or stack page");
    let mut call_into_extension = code;
    call_into_extension.splice(18..18, [0x41c0, 21]);
    assert!(!accepted(fixture::autonomous(&call_into_extension)));
}

#[test]
fn unsupported_program_has_a_named_build_decision() {
    for (word, reason) in [
        (0x7d24, "timer"),
        (0x7de2, "DMA"),
        (0x7d06, "unsupported"),
        (0x0d00, "repeat"),
    ] {
        let mut code = fixture::stream();
        code.splice(15..15, [0x0480, word]);
        let file = synth::ncch(&NcchSpec {
            romfs: vec![("bad".into(), fixture::autonomous(&code))],
            ..Default::default()
        });
        let images = components(&file).unwrap();
        let upload = images.values().next().unwrap();
        assert!(upload.program.is_none());
        assert!(upload.reason.as_deref().unwrap().contains(reason));
    }
}

#[test]
fn calls_require_an_acyclic_balanced_return_path() {
    let valid = fixture::calls();
    let mut recursive = valid.clone();
    recursive[19] = 18;
    let mut missing = valid.clone();
    missing.pop();
    let mut outside = valid.clone();
    outside[19] = 0xffff;
    for (code, supported) in [
        (valid, true),
        (recursive, false),
        (missing, false),
        (outside, false),
    ] {
        let file = synth::ncch(&NcchSpec {
            romfs: vec![("call".into(), fixture::autonomous(&code))],
            ..Default::default()
        });
        let images = components(&file).unwrap();
        let image = images.values().next().unwrap();
        assert_eq!(image.program.is_some(), supported);
    }
}

#[test]
fn interrupt_needs_an_acknowledged_fixed_vector_and_return() {
    for (idx, word, supported) in [
        (6, 0x7d02, true),
        (6, 0x7d04, false),
        (8, 0x4580, false),
        (27, 0x0280, false),
        (28, 0x7d08, false),
    ] {
        let mut code = fixture::interrupt();
        code[idx] = word;
        let file = synth::ncch(&NcchSpec {
            romfs: vec![("irq".into(), fixture::autonomous(&code))],
            ..Default::default()
        });
        let images = components(&file).unwrap();
        let image = images.values().next().unwrap();
        assert_eq!(image.program.is_some(), supported);
    }
}

#[test]
fn each_fixed_line_requires_matching_enable_and_route() {
    for line in 0..3u16 {
        for mismatch in [false, true] {
            let mut code = fixture::interrupt();
            code[27] = 0x80 | (0x100 << line);
            code[28] = 0x7d06 + 2 * ((line + u16::from(mismatch)) % 3);
            let vector = 6 + usize::from(line) * 8;
            code.splice(6..6, vec![0; vector - 6]);
            code.insert(vector + 1, 0);
            code[1] = u16::try_from(vector + 4).unwrap();
            let file = synth::ncch(&NcchSpec {
                romfs: vec![("line".into(), fixture::autonomous(&code))],
                ..Default::default()
            });
            let images = components(&file).unwrap();
            assert_eq!(images.values().next().unwrap().program.is_some(), !mismatch);
        }
    }
}

#[test]
fn startup_handshake_stays_on_the_mixer() {
    let file = synth::ncch(&NcchSpec {
        romfs: vec![
            ("one".into(), fixture::standard(1)),
            ("three".into(), fixture::standard(3)),
        ],
        ..Default::default()
    });
    let images = components(&file).unwrap();
    assert_eq!(images.len(), 2);
    assert!(images.values().all(|u| u.program.is_none()));
}

#[test]
fn distinct_uploads_in_program_and_romfs_are_lifted_once() {
    let a = upload(0xf4);
    let b = upload(0x34);
    let files = [("audio.cdc", a.clone()), ("dir/other.bin", b.clone())];
    let x = synth::x3dsx(&X3dsxSpec {
        code: vec![0xe12f_ff1e],
        rodata: a
            .as_chunks::<4>()
            .0
            .iter()
            .copied()
            .map(u32::from_le_bytes)
            .collect(),
        romfs: Some(synth::romfs_level3(&files)),
        ..Default::default()
    });
    let n = synth::ncch(&NcchSpec {
        code: a.clone(),
        romfs: vec![("audio.bin".into(), b.clone())],
        ..Default::default()
    });
    for file in [x, n] {
        assert_eq!(relift_3ds::dsp::upload_count(&file).unwrap(), 2);
        let images = components(&file).unwrap();
        assert_eq!(images.len(), 2);
        for bytes in [&a, &b] {
            let image = &images[&sha256_hex(bytes)];
            assert_eq!(image.size, bytes.len());
            let program = image.program.as_ref().unwrap();
            assert_eq!(program.blocks.len(), 9);
            assert!(program.stops.is_empty());
            let output = image.emit();
            assert_eq!(output.undefined, 0);
            let map = format!("{}_unit_map0", image.symbol);
            assert!(output.files.iter().any(|f| f.text.contains(&map)));
            assert!(!output.files.iter().any(|f| f.name == "unit.c"));
            assert!(
                output
                    .files
                    .iter()
                    .any(|f| f.text.contains("rl_teak_data_write("))
            );
        }
    }
}

#[test]
fn initialized_rings_must_fit_and_stay_separate() {
    for table in [true, false] {
        let file = fixture::initialized_pipe(table);
        assert!(accepted(file.clone()));
        let off = u32::from_le_bytes(file[0x150..0x154].try_into().unwrap()) as usize;
        for (index, value) in [(0, 0x34), (2, 0), (8, 5), (10, 0x60), (12, 10), (18, 4)] {
            let mut bad = file.clone();
            bad[off + index] = value;
            use sha2::{Digest, Sha256};
            let hash = Sha256::digest(&bad[off..]);
            bad[0x160..0x180].copy_from_slice(&hash);
            assert!(!accepted(bad));
        }
    }
}
