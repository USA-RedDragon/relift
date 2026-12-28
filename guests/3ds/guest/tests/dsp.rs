use relift_3ds::{dsp::components, program::sha256_hex};
use relift_3ds_formats::synth::{self, NcchSpec, X3dsxSpec};
#[path = "dsp/upload.rs"]
mod fixture;
use fixture::upload;

#[test]
fn selector_cannot_admit_an_executable_stop_or_disqualify_an_operand() {
    use relift_3ds::dsp::components_with_handshake;
    for (code, supported) in [
        ([0x0000, 0x0020, 0x0000], false),
        ([0x0037, 0x0020, 0x0000], true),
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
