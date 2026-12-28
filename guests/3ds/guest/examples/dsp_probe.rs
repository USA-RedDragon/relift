//! Emit an authored 3DSX's DSP programs for the runtime IPC test.

#[path = "../tests/dsp/upload.rs"]
mod fixture;

use relift_3ds::dsp::{components_with_handshake, registry};
use relift_3ds_formats::synth::{self, X3dsxSpec};
use relift_cache::write_if_changed;
use std::{fs, path::PathBuf};

fn component(code: &[u16], data: &[u16]) -> Vec<u8> {
    use sha2::{Digest, Sha256};
    let mut file = vec![0; 0x300];
    file[0x100..0x104].copy_from_slice(b"DSP1");
    file[0x108..0x10a].fill(255);
    file[0x10e] = 2;
    let code = [code, &[0x57f0]].concat();
    for (base, kind, words) in [(0x120, 0, code.as_slice()), (0x150, 2, data)] {
        let bytes: Vec<_> = words.iter().copied().flat_map(u16::to_le_bytes).collect();
        let offset = u32::try_from(file.len()).unwrap();
        let len = u32::try_from(bytes.len()).unwrap();
        file[base..base + 4].copy_from_slice(&offset.to_le_bytes());
        file[base + 8..base + 12].copy_from_slice(&len.to_le_bytes());
        file[base + 15] = kind;
        file[base + 16..base + 48].copy_from_slice(&Sha256::digest(&bytes));
        file.extend(bytes);
    }
    let size = u32::try_from(file.len()).unwrap();
    file[0x104..0x108].copy_from_slice(&size.to_le_bytes());
    file
}

fn copy(code: &mut Vec<u16>, source: u16, target: u16) {
    code.extend([
        0x0400 | (source >> 8),
        0x6d00 | (source & 255),
        0x0400 | (target >> 8),
        0x7d00 | (target & 255),
    ]);
}

fn bus(write: bool, config: u16, address: u32) -> Vec<u8> {
    let lo = address as u16;
    let hi = (address >> 16) as u16;
    let mut code = Vec::new();
    let mut data = Vec::new();
    for (target, value) in [
        (0x80e2, config),
        (0x80e4, if write { 0x100 } else { 0 }),
        (0x80e6, 1),
        (0x8184, 1),
        (0x81c0, if write { 32 } else { lo }),
        (0x81c2, if write { 0 } else { hi }),
        (0x81c4, if write { lo } else { 32 }),
        (0x81c6, if write { hi } else { 0 }),
        (0x81c8, 2),
        (0x81da, if write { 0x470 } else { 0x407 }),
        (0x81de, 0x40c0),
        (0x82be, 1),
    ] {
        copy(&mut code, u16::try_from(data.len()).unwrap(), target);
        data.push(value);
    }
    if write {
        data.resize(32, 0);
        data.extend([0x0123, 0xfedc]);
    }
    copy(&mut code, 32, 0x82c6);
    copy(&mut code, 33, 0x82c6);
    component(&code, &data)
}

fn stopped(reachable: bool) -> Vec<u8> {
    let mut code = vec![if reachable { 0 } else { 0x0037 }, 0x0020];
    for target in [0x80c0, 0x80c4, 0x80c8] {
        copy(&mut code, 0, target);
    }
    for (source, target) in [
        (1, 0x80c8),
        (0, 0x82be),
        (2, 0x82c6),
        (3, 0x82c6),
        (4, 0x80c8),
        (5, 0x80cc),
    ] {
        copy(&mut code, source, target);
    }
    let mut file = component(&code, &[1, 0x20, 18, 52, 4, 0x8000]);
    file[0x10f] = 1;
    file
}

fn handshake(flags: u8, body: &[(u16, u16)]) -> Vec<u8> {
    handshake_with_data(flags, body, &[])
}

fn handshake_with_data(flags: u8, body: &[(u16, u16)], extra: &[u16]) -> Vec<u8> {
    let mut data = vec![0; 0x110];
    data[16..16 + extra.len()].copy_from_slice(extra);
    data[0] = 1;
    data[1] = 0x20;
    data[5] = 4;
    data[6] = 0x8000;
    data[7] = 0x60c;
    data[14] = 6;
    data[8..14].copy_from_slice(&[0x2000, 0x200, 158, 2, 0x407, 0x40c0]);
    data[0x34..0x3e].copy_from_slice(&[0x60, 8, 6, 0x8002, 4, 0x70, 8, 6, 6, 5]);
    data[0x63] = 0x0123;
    data[0x60] = 0xfedc;
    data[0x100] = 0xaaaa;
    let mut code = Vec::new();
    for target in [0x80c0, 0x80c4, 0x80c8] {
        copy(&mut code, 0, target);
    }
    copy(&mut code, 1, 0x80c8);
    for &(source, target) in body {
        copy(&mut code, source, target);
    }
    let mut file = component(&code, &data);
    file[0x10f] = flags;
    if flags == 3 {
        file[0x10d] = 2;
        file[0x110..0x114].copy_from_slice(&0x100_u32.to_le_bytes());
        file[0x114..0x118].copy_from_slice(&0x214_u32.to_le_bytes());
    }
    file
}

fn main() -> Result<(), Box<dyn std::error::Error>> {
    let dir = PathBuf::from(
        std::env::args_os()
            .nth(1)
            .ok_or("expected output directory")?,
    );
    let commands = [(0x80ca, 2), (0x80ca, 3), (0x80ca, 4)];
    let sem = [
        (0, 0x82be),
        (0x80d2, 0x82c6),
        (0x80d2, 0x80d0),
        (0x80d2, 0x82c6),
        (5, 0x80c8),
        (6, 0x80cc),
    ];
    let timers = [
        (0, 0x82be),
        (5, 0x8024),
        (1, 0x8034),
        (7, 0x8020),
        (7, 0x8030),
        (2, 0x8022),
        (0, 0x8022),
        (0, 0x8032),
        (0, 0x8032),
        (0x8028, 0x82c6),
        (0x8038, 0x82c6),
        (5, 0x80c8),
        (6, 0x80cc),
    ];
    let mut frame = vec![
        (1, 0x80e2),
        (0, 0x80e6),
        (0, 0x8184),
        (8, 0x81c2),
        (9, 0x81c4),
        (10, 0x81c8),
        (5, 0x81ce),
        (11, 0x81d0),
        (12, 0x81da),
        (13, 0x81de),
        (0, 0x82be),
    ];
    for sample in 0x1fe..0x29e {
        frame.extend([(sample, 0x82c6); 2]);
    }
    frame.extend([(5, 0x80c8), (6, 0x80cc)]);
    let mut panned = vec![
        (1, 0x80e2),
        (0, 0x80e6),
        (0, 0x8184),
        (8, 0x81c2),
        (9, 0x81c4),
        (5, 0x81c8),
        (5, 0x81ce),
        (11, 0x81d0),
        (12, 0x81da),
        (13, 0x81de),
        (2, 0x80e2),
        (16, 0x81c0),
        (17, 0x81c4),
        (11, 0x81ce),
        (13, 0x81de),
        (0, 0x82be),
    ];
    for i in 0..160_u16 {
        let left = if i < 2 { 2 } else { 0x200 + (i - 2) % 4 };
        let right = if i < 4 { 2 } else { 0x210 + ((i - 4) & 2) };
        panned.extend([(left, 0x82c6), (right, 0x82c6)]);
    }
    panned.extend([(5, 0x80c8), (6, 0x80cc)]);
    let mut long = vec![(0, 0x82be)];
    long.extend([(0, 0x82c6); 322]);
    long.extend([(5, 0x80c8), (6, 0x80cc)]);
    let mut echo = Vec::new();
    for (src, dst) in [
        (0, 0x82be),
        (1, 0x82c6),
        (1, 0x82c6),
        (0x80c6, 0x80c4),
        (2, 0x80cc),
        (0x80c4, 0x82c6),
        (1, 0x82c6),
    ] {
        copy(&mut echo, src, dst);
    }
    let mut slots = Vec::new();
    for (src, dst) in [
        (0, 0x82be),
        (1, 0x80c0),
        (2, 0x80c4),
        (3, 0x80c8),
        (1, 0x82c6),
        (2, 0x82c6),
        (0x80c2, 0x80c0),
        (0x80c2, 0x80c4),
        (0x80c6, 0x80c8),
    ] {
        copy(&mut slots, src, dst);
    }
    let mut bounds = fixture::standard(1);
    bounds[0x150..0x154].copy_from_slice(&u32::MAX.to_le_bytes());
    let mut overlap = fixture::standard(1);
    overlap[0x150..0x154].copy_from_slice(&0x300_u32.to_le_bytes());
    let direct = |code: &[u16]| {
        let mut bytes = fixture::autonomous(code);
        bytes[0x10f] = 0;
        bytes
    };
    let files = [
        ("standard.cdc", fixture::standard(1)),
        ("special.cdc", fixture::standard(3)),
        ("left.cdc", fixture::upload(0xf4)),
        ("right.cdc", fixture::upload(0x34)),
        ("bus.cdc", bus(false, 0x22, 0x20000008)),
        ("write.cdc", bus(true, 0x20, 0x20000008)),
        ("pipe.cdc", handshake(1, &commands)),
        ("cfg.cdc", handshake(3, &commands)),
        ("sem.cdc", handshake(1, &[sem, sem].concat())),
        (
            "irq.cdc",
            handshake(1, &[(5, 0x80c8), (6, 0x80cc), (6, 0x80cc), (5, 0x80c8)]),
        ),
        ("timers.cdc", handshake(1, &timers)),
        ("frame.cdc", handshake(3, &frame)),
        (
            "command.cdc",
            handshake(1, &[(0x80ca, 2), (14, 0x80c8), (6, 0x80cc)]),
        ),
        ("long.cdc", handshake(1, &long)),
        ("blocked.cdc", handshake(1, &[(0, 2)])),
        ("byte.cdc", bus(true, 0, 0x20000008)),
        ("half.cdc", bus(false, 0x10, 0x27fffffe)),
        ("end.cdc", bus(false, 0x20, 0x28000000)),
        ("stream.cdc", fixture::split_stream()),
        ("calls.cdc", fixture::autonomous(&fixture::calls())),
        ("handler.cdc", fixture::autonomous(&fixture::interrupt())),
        ("trap.cdc", stopped(true)),
        ("operand.cdc", stopped(false)),
        ("pan.cdc", handshake_with_data(3, &panned, &[9, 0x210])),
        ("bounds.cdc", bounds),
        ("overlap.cdc", overlap),
        ("events.cdc", fixture::autonomous(&fixture::event_stream())),
        ("echo.cdc", component(&echo, &[1, 0, 0x90])),
        ("slots.cdc", component(&slots, &[1, 11, 12, 13])),
        ("initialized.cdc", fixture::initialized_pipe(false)),
        ("table.cdc", fixture::initialized_pipe(true)),
        (
            "signed-pcm.cdc",
            fixture::autonomous(&fixture::signed_pcm_stream()),
        ),
        ("reached.cdc", direct(&[0x0400, 0x0020, 0x57f0])),
        ("extension.cdc", direct(&[0x0037, 0x0020, 0x57f0])),
    ];
    let file = synth::x3dsx(&X3dsxSpec {
        code: vec![0xe12f_ff1e],
        romfs: Some(synth::romfs_level3(&files)),
        ..Default::default()
    });
    let images = components_with_handshake(&file, |bytes| {
        files[6..15]
            .iter()
            .chain(&files[21..24])
            .chain(&files[32..])
            .any(|(_, data)| bytes == data)
    })?;
    assert_eq!(images.len(), files.len());
    write_if_changed(&dir.join("uploads.c"), registry(&images).as_bytes())?;
    let mut header = String::from("extern const rl_3ds_dsp rl_3ds_uploads[];\n");
    for (i, (_, bytes)) in files.iter().enumerate() {
        let data: Vec<_> = bytes.iter().map(u8::to_string).collect();
        header.push_str(&format!(
            "static const uint8_t upload_{i}[] = {{{}}};\n",
            data.join(",")
        ));
    }
    write_if_changed(&dir.join("uploads.h"), header.as_bytes())?;
    for upload in images.values() {
        let Some(image) = &upload.program else {
            continue;
        };
        let out = dir.join(&upload.symbol);
        fs::create_dir_all(&out)?;
        write_if_changed(&out.join("table.c"), image.table.as_bytes())?;
        write_if_changed(
            &out.join(relift_emit::PRELUDE_NAME),
            relift_emit::PRELUDE.as_bytes(),
        )?;
        let emitted = upload.emit();
        assert_eq!(emitted.undefined, 0);
        for f in emitted.files {
            write_if_changed(&out.join(f.name), f.text.as_bytes())?;
        }
    }
    Ok(())
}
