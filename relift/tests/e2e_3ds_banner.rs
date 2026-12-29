mod tiny;

use relift_3ds_formats::banner::{Banner, Encoding};
use relift_3ds_formats::synth::{ExHeaderSpec, NcchSpec, ncch};

fn word(blob: &mut [u8], at: usize, value: u32) {
    blob[at..at + 4].copy_from_slice(&value.to_le_bytes());
}

fn authored_cgfx() -> Vec<u8> {
    let mut b = vec![0; 0xE8];
    for (at, tag) in [
        (0, b"CGFX"),
        (0x14, b"DATA"),
        (0x9C, b"DICT"),
        (0xDC, b"IMAG"),
    ] {
        b[at..at + 4].copy_from_slice(tag);
    }
    for (at, value) in [
        (4, 0x0014_FEFF),
        (8, 0x0500_0000),
        (12, 0xE8),
        (16, 2),
        (0x18, 0xC8),
        (0x1C, 1),
        (0x20, 0x7C),
        (0xA0, 0x2C),
        (0xA4, 1),
        (0xC0, 8),
        (0xC4, 16),
        (0xE0, 12),
    ] {
        word(&mut b, at, value);
    }
    b[0xC8..0xCF].copy_from_slice(b"widget\0");
    b[0xD4..0xD8].copy_from_slice(b"CMDL");
    b[0xE4..].copy_from_slice(b"TILE");
    b
}

fn authored_cwav() -> Vec<u8> {
    let mut b = vec![0; 0xB0];
    for (at, tag) in [(0, b"CWAV"), (0x40, b"INFO"), (0xA0, b"DATA")] {
        b[at..at + 4].copy_from_slice(tag);
    }
    for (at, val) in [
        (4, 0x0040_FEFF),
        (8, 0x0201_0000),
        (12, 0xB0),
        (16, 2),
        (0x14, 0x7000),
        (0x18, 0x40),
        (0x1C, 0x60),
        (0x20, 0x7001),
        (0x24, 0xA0),
        (0x28, 0x10),
        (0x44, 0x60),
        (0x48, 1),
        (0x4C, 32000),
        (0x54, 2),
        (0x5C, 2),
        (0x60, 0x7100),
        (0x64, 0x14),
        (0x68, 0x7100),
        (0x6C, 0x28),
        (0x70, 0x1F00),
        (0x7C, u32::MAX),
        (0x84, 0x1F00),
        (0x88, 4),
        (0x90, u32::MAX),
        (0xA4, 0x10),
    ] {
        word(&mut b, at, val);
    }
    b[0xA8..].copy_from_slice(b"ABCDWXYZ");
    b
}

fn authored_cbmd(cgfx: &[u8], sound: &[u8]) -> Vec<u8> {
    let mut b = vec![0; 0x88];
    b[..4].copy_from_slice(b"CBMD");
    for at in [8, 0x3C] {
        let start = b.len() as u32;
        word(&mut b, at, start);
        b.extend_from_slice(&((cgfx.len() as u32) << 8 | 0x11).to_le_bytes());
        for group in cgfx.chunks(8) {
            b.push(0);
            b.extend_from_slice(group);
        }
    }
    let start = b.len() as u32;
    word(&mut b, 0x84, start);
    b.extend_from_slice(sound);
    b
}

#[test]
fn banner_locale_names_wave_encodings_and_extent_checks() -> Result<(), Box<dyn std::error::Error>>
{
    let graphics = authored_cgfx();
    let wave = authored_cwav();
    let b = Banner::parse(&authored_cbmd(&graphics, &wave))?;
    let common = b.graphics[0].as_ref().ok_or("missing common graphics")?;
    let local = b.graphics[13].as_ref().ok_or("missing locale graphics")?;
    assert!(std::ptr::eq(
        b.graphics_for(0).ok_or("missing fallback")?,
        common
    ));
    assert!(std::ptr::eq(
        b.graphics_for(12).ok_or("missing local override")?,
        local
    ));
    assert_eq!(local.resources[0].name, b"widget");
    assert_eq!(local.resources[0].object, 0xD4);
    assert_eq!(local.images.first(), Some(&(0xE4..0xE8)));
    for (id, encoding, len) in [
        (0, Encoding::Pcm8, 2),
        (1, Encoding::Pcm16, 4),
        (2, Encoding::DspAdpcm, 2),
        (3, Encoding::ImaAdpcm, 1),
    ] {
        let mut wav = wave.clone();
        if id > 1 {
            wav.splice(0xA0..0xA0, [0; 0x60]);
            for (at, val) in [
                (12, 0x110),
                (0x1C, 0xC0),
                (0x24, 0x100),
                (0x44, 0xC0),
                (0x78, 0x02FE + id),
                (0x7C, 0x30),
                (0x8C, 0x02FE + id),
                (0x90, 0x4A),
            ] {
                word(&mut wav, at, val);
            }
        }
        wav[0x48] = id as u8;
        let banner = Banner::parse(&authored_cbmd(&graphics, &wav))?;
        let sound = banner.sound.ok_or("missing sound")?;
        let start = if id > 1 { 0x108 } else { 0xA8 };
        assert_eq!(
            (sound.encoding, sound.rate, sound.frames),
            (encoding, 32000, 2)
        );
        assert_eq!(
            sound.samples,
            [start..start + len, start + 4..start + 4 + len]
        );
    }
    for at in [0x20, 0xC0, 0xC4, 0xE0] {
        let mut bad_graphics = graphics.clone();
        word(&mut bad_graphics, at, 0x7FFF_FFFF);
        assert!(Banner::parse(&authored_cbmd(&bad_graphics, &wave)).is_err());
    }
    let mut bad_wave = wave;
    word(&mut bad_wave, 0x88, 0x100);
    assert!(Banner::parse(&authored_cbmd(&graphics, &bad_wave)).is_err());
    Ok(())
}

#[test]
fn import_reports_banner_assets_only_in_verbose_mode() -> Result<(), Box<dyn std::error::Error>> {
    let banner = authored_cbmd(&authored_cgfx(), &authored_cwav());
    let mut damaged = banner.clone();
    damaged[0x84..0x88].fill(0xFF);
    for (case, data, expected) in [
        (
            "valid",
            banner,
            "Home menu banner: 2 graphics entries, 2 named resources, 2 audio channels",
        ),
        ("damaged", damaged, "Home menu banner could not be read"),
    ] {
        let root = tiny::scratch(&format!("e2e-3ds-cbmd-{case}"));
        let image = root.join("probe.cxi");
        let mut code = vec![0; 0x2100];
        code[..4].copy_from_slice(&0xE12F_FF1Eu32.to_le_bytes());
        let bytes = ncch(&NcchSpec {
            exheader: Some(ExHeaderSpec {
                text: (0x0010_0000, 4),
                ..Default::default()
            }),
            code,
            extra: vec![("banner".into(), data)],
            ..Default::default()
        });
        relift_cache::write_if_changed(&image, &bytes)?;
        for (mode, flag) in [("normal", None), ("verbose", Some("-v"))] {
            let project = root.join(mode);
            std::fs::create_dir_all(&project)?;
            let cache = project.join("cache");
            let mut args = vec!["--cache-dir", cache.to_str().ok_or("cache path")?];
            args.extend(flag);
            args.extend(["import", image.to_str().ok_or("input path")?]);
            let out = tiny::relift(&project, &args);
            let log = String::from_utf8(out.stderr)?;
            assert!(out.status.success(), "{case} {mode}: {log}");
            let manifest: toml::Table =
                std::fs::read_to_string(project.join("relift.toml"))?.parse()?;
            let dir = manifest["game"]["import_dir"]
                .as_str()
                .ok_or("import directory")?;
            let found = std::fs::read(project.join(dir).join("program.cxi"))?;
            assert_eq!(found, bytes);
            if flag.is_some() {
                assert!(log.contains(expected), "{case} {mode}: {log}");
            } else {
                assert!(!log.contains("Home menu banner"), "{case} {mode}: {log}");
            }
        }
    }
    Ok(())
}
