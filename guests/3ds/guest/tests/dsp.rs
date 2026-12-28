use relift_3ds::{dsp::components, program::sha256_hex};
use relift_3ds_formats::synth::{self, NcchSpec, X3dsxSpec};
use sha2::{Digest, Sha256};

fn upload(right: u8) -> Vec<u8> {
    let words = [
        0x0482,
        0x0501,
        0x7dbe,
        0x0512,
        0x7dc6,
        0x0500 | u16::from(right),
        0x7dc6,
        0x0000,
    ];
    let mut file = vec![0; 0x300];
    file.extend(words.into_iter().flat_map(u16::to_le_bytes));
    file[0x100..0x104].copy_from_slice(b"DSP1");
    file[0x104..0x108].copy_from_slice(&0x310_u32.to_le_bytes());
    file[0x108] = 1;
    file[0x10e] = 1;
    file[0x120..0x124].copy_from_slice(&0x300_u32.to_le_bytes());
    file[0x128] = 16;
    let digest = Sha256::digest(&file[0x300..]);
    file[0x130..0x150].copy_from_slice(&digest);
    file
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
        let images = components(&file).unwrap();
        assert_eq!(images.len(), 2);
        for bytes in [&a, &b] {
            let image = &images[&sha256_hex(bytes)];
            assert_eq!(image.size, bytes.len());
            assert_eq!(image.program.blocks.len(), 9);
            assert!(image.program.stops.is_empty());
            let output = image.emit();
            assert_eq!(output.undefined, 0);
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
