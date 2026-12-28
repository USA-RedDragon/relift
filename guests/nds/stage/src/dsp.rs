use relift_stage::BoxError;
use std::collections::BTreeMap;
use std::fmt::Write;
use std::path::{Path, PathBuf};

pub(super) struct Program<'a> {
    pub host: relift_nds::program::Host<'a>,
    pub title: &'a str,
    pub units: &'a [relift_nds::program::LiftedUnit],
    pub wasi: bool,
    pub bundled: bool,
}

impl Program<'_> {
    pub fn write(
        mut self,
        dir: &Path,
        parsed: &relift_nds_formats::Rom<'_>,
        p: &super::Project,
    ) -> Result<Vec<PathBuf>, BoxError> {
        let rom = parsed.bytes();
        relift_cache::write_if_changed(&dir.join("rom.bin"), rom)?;
        let blobs: Vec<&[u8]> = self.units.iter().map(|u| u.blob.as_slice()).collect();
        let mut files = Vec::new();
        if p.dsi {
            files = emit(dir, parsed)?;
        }
        self.host.teak = !files.is_empty();
        let mut program = relift_nds::program::program_c_with_mods(
            self.title,
            self.units,
            &p.args,
            self.host,
            self.bundled,
        );
        super::append_save_identity(&mut program, self.wasi, &p.image_id);
        for (n, text) in [
            ("data.c", relift_nds::program::data_c(rom, &blobs)),
            ("program.c", program),
        ] {
            let path = dir.join(n);
            relift_cache::write_if_changed(&path, text.as_bytes())?;
            files.push(path);
        }
        Ok(files)
    }
}

type Images = BTreeMap<BTreeMap<u32, u16>, String>;

fn scan(images: &mut Images, bytes: &[u8], origin: &str, start: usize) {
    for (at, tag) in bytes.windows(4).enumerate() {
        if tag == b"TLF0"
            && let Some(code) = relift_nds_formats::tlf::discover(&bytes[at..])
        {
            images
                .entry(code)
                .or_insert_with(|| format!("{origin}+{:#x}", start + at));
        }
    }
}

fn emit(dir: &Path, parsed: &relift_nds_formats::Rom<'_>) -> Result<Vec<PathBuf>, BoxError> {
    let mut images = Images::new();
    for i in 0..parsed.fat.len() {
        if let Ok(bytes) = parsed.file_bytes(u32::try_from(i)?)
            && let Some(code) = relift_nds_formats::tlf::discover(bytes)
        {
            images.entry(code).or_insert_with(|| format!("FAT[{i}]"));
        }
    }
    let arm9 = parsed.arm9()?;
    let mut start = 0;
    for (i, block) in arm9.autoloads.iter().enumerate() {
        scan(
            &mut images,
            &arm9.image[start..block.range.start],
            "ARM9",
            start,
        );
        scan(
            &mut images,
            arm9.autoload_data(block),
            &format!("autoload[{i}]"),
            0,
        );
        start = block.range.end;
    }
    scan(&mut images, &arm9.image[start..], "ARM9", start);
    if let Some((_, bytes)) = parsed.twl_binary(relift_nds_formats::Cpu::Arm9)? {
        scan(&mut images, bytes, "ARM9i", 0);
    }
    for (i, overlay) in parsed.overlays9.iter().enumerate() {
        scan(
            &mut images,
            &parsed.overlay_data(overlay)?,
            &format!("overlay9[{i}]"),
            0,
        );
    }
    let mut files = Vec::new();
    let mut index = String::from("#include <relift/teak/dispatch.h>\n");
    let mut entries = String::new();
    for (k, (words, origin)) in images.iter().enumerate() {
        let symbol = format!("rl_nds_teak_{k}");
        writeln!(index, "static const rl_teak_word {symbol}_code[] = {{")?;
        for (address, word) in words {
            writeln!(index, "    {{{address}, {word}}},")?;
        }
        writeln!(index, "}};")?;
        let prepared = relift_cpu_teak_frontend::prepare(&symbol, words, &[0]).and_then(|image| {
            let opts = relift_emit::Options {
                unit_symbol: format!("{symbol}_unit"),
                ..Default::default()
            };
            let out =
                relift_emit::emit_blocks(&relift_cpu_teak_frontend::Teak, &image.blocks, &opts);
            if out.undefined != 0 {
                return Err("teak.image.undefined".into());
            }
            Ok((image, out))
        });
        let (image, out) = match prepared {
            Ok(pair) => pair,
            Err(reason) => {
                let diagnostic = format!("DSi DSP TLF {k}: {reason}");
                eprintln!("{diagnostic}; upload will stop");
                writeln!(
                    entries,
                    "    {{0, {symbol}_code, {}, {diagnostic:?}, {origin:?}}},",
                    words.len()
                )?;
                continue;
            }
        };
        let path = dir.join(format!("teak_{k}"));
        std::fs::create_dir_all(&path)?;
        relift_cache::write_if_changed(
            &path.join(relift_emit::PRELUDE_NAME),
            relift_emit::PRELUDE.as_bytes(),
        )?;
        for f in out.files {
            if f.name.starts_with("shard") && f.name.ends_with(".c") {
                let dst = path.join(f.name);
                relift_cache::write_if_changed(&dst, f.text.as_bytes())?;
                files.push(dst);
            }
        }
        let dst = path.join("table.c");
        relift_cache::write_if_changed(&dst, image.table.as_bytes())?;
        files.push(dst);
        writeln!(index, "extern const rl_teak_image {symbol};")?;
        writeln!(
            entries,
            "    {{&{symbol}, {symbol}_code, {}, 0, {origin:?}}},",
            words.len()
        )?;
    }
    if !images.is_empty() {
        let dst = dir.join("teak_images.c");
        writeln!(
            index,
            "const rl_teak_upload rl_nds_teak_images[] = {{\n{entries}    {{0,0,0,0,0}}\n}};"
        )?;
        relift_cache::write_if_changed(&dst, index.as_bytes())?;
        files.push(dst);
    }
    Ok(files)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn compile_an_embedded_mailbox_program_once_for_reset() {
        for case in ["dma", "unused", "selected", "mixed", "embedded"] {
            build_title(case);
        }
    }

    #[test]
    fn autoload_boundaries_are_not_one_program() {
        let mut spec = relift_nds_formats::synth::Spec::default();
        let descriptor = b"TLF0\0\x01\0\0\0\0\x02\0\0\0\0\0\x14\0\0\0";
        let mut first = descriptor.to_vec();
        first.extend_from_slice(&0x57f0u16.to_le_bytes());
        first.extend_from_slice(&[0; 2]);
        first.extend_from_slice(descriptor);
        spec.arm9.autoloads[0].data = first;
        spec.arm9.autoloads[1].data = vec![0x80, 0x04, 0, 0];
        let rom = relift_nds_formats::synth::rom(&spec);
        let parsed = relift_nds_formats::Rom::parse(&rom).unwrap();
        let root = std::env::temp_dir().join(format!("rl-teak-auto-{}", std::process::id()));
        std::fs::create_dir_all(&root).unwrap();
        let p = crate::Project {
            rom: rom.clone(),
            dsi: true,
            title: String::new(),
            slot1: Vec::new(),
            args: Vec::new(),
            image_id: [0; 32],
            dsi_content_id: None,
        };
        let files = Program {
            host: relift_nds::program::Host::MAIN,
            title: "autoload",
            units: &[],
            wasi: false,
            bundled: false,
        }
        .write(&root, &parsed, &p)
        .unwrap();
        assert!(files.iter().any(|p| p.ends_with("teak_0/table.c")));
        assert!(!root.join("teak_1").exists());
        assert!(
            std::fs::read_to_string(root.join("teak_images.c"))
                .unwrap()
                .contains("autoload[0]+0x0")
        );
        std::fs::remove_dir_all(root).unwrap();
    }

    fn embedded(program: &[u8]) -> Vec<u8> {
        let mut segment = vec![0xaa; 1024];
        segment[27..27 + program.len()].copy_from_slice(program);
        segment
    }

    fn build_title(case: &str) {
        let mut bytes = b"TLF0\0\x01\0\0\0\0\x10\0\0\0\0\0\x14\0\0\0".to_vec();
        for word in [
            0x0480u16, 0x6dc2, 0x7dc0, 0x0503, 0x7dcc, 0x0400, 0x7d07, 0x57f0,
        ] {
            bytes.extend_from_slice(&word.to_le_bytes());
        }
        let mut audio = bytes[..20].to_vec();
        for i in 0..16u16 {
            for word in [0x0400, 0x6d00 | i, 0x0482, 0x7dc6] {
                audio.extend_from_slice(&word.to_le_bytes());
            }
        }
        audio.extend_from_slice(&0x57f0u16.to_le_bytes());
        let size = u16::try_from(audio.len() - 20).unwrap();
        audio[10..12].copy_from_slice(&size.to_le_bytes());
        let root = std::env::temp_dir().join(format!("rl-teak-{}", std::process::id()));
        let dir = root.join("c");
        std::fs::create_dir_all(&dir).unwrap();
        let mut truncated = bytes[..20].to_vec();
        truncated[10] = 2;
        let mut bad = truncated.clone();
        bad.extend_from_slice(&0x80c0u16.to_le_bytes());
        let mut spec = relift_nds_formats::synth::Spec {
            dsi: Some(relift_nds_formats::synth::DsiSpec {
                mbk9: 0,
                ..Default::default()
            }),
            files: vec![
                ("short.tlf".into(), truncated),
                ("ordinary.bin".into(), embedded(&bytes)),
            ],
            ..Default::default()
        };
        if case == "selected" || case == "embedded" {
            spec.dsi.as_mut().unwrap().arm9i = embedded(&bad);
        } else {
            spec.files.push(("bad.tlf".into(), bad));
        }
        if case == "embedded" {
            spec.overlays9.push(relift_nds_formats::synth::OverlaySpec {
                id: 0,
                ram: 0x0220_0000,
                data: embedded(&audio),
                bss: 0,
                compress: true,
                authenticated: false,
                static_init: (0, 0),
            });
        }
        if case == "mixed" {
            spec.files.push(("pcm.tlf".into(), audio));
            spec.files.push(("a.tlf".into(), bytes.clone()));
            spec.files.push(("b.tlf".into(), bytes.clone()));
        }
        if case == "dma" {
            let mut dma = b"TLF0\0\x01\0\0\0\0\x12\0\0\0\0\0\x14\0\0\0".to_vec();
            for word in [
                0x0400u16, 0x6d00, 0x0481, 0x7dde, 0x6d8c, 0x0400, 0x7d08, 0x0000, 0x57f0,
            ] {
                dma.extend_from_slice(&word.to_le_bytes());
            }
            spec.files.push(("dma.tlf".into(), dma));
            let mut icu = bytes[..20].to_vec();
            for word in [
                0x0400u16, 0x6d00, 0x0482, 0x7d0e, 0x7d04, 0x0000, 0x0000, 0x6d7e, 0x0400, 0x7d07,
                0x57f0,
            ] {
                icu.extend_from_slice(&word.to_le_bytes());
            }
            icu[10] = 22;
            spec.files.push(("icu.tlf".into(), icu));
            let mut timer = bytes[..20].to_vec();
            for word in [
                0x0400u16, 0x6d00, 0x0480, 0x7d20, 0x0000, 0x6d28, 0x0400, 0x7d07, 0x57f0,
            ] {
                timer.extend_from_slice(&word.to_le_bytes());
            }
            timer[10] = 18;
            spec.files.push(("timer.tlf".into(), timer));
            for (name, send, read) in [("pause", 0x7d30, 0x6d20), ("update", 0x7d20, 0x6d30)] {
                let mut cross = bytes[..20].to_vec();
                for word in [
                    0x0400u16, 0x6d00, 0x0480, send, read, 0x0400, 0x7d07, 0x57f0,
                ] {
                    cross.extend_from_slice(&word.to_le_bytes());
                }
                spec.files.push((format!("{name}.tlf"), cross));
            }
            let mut refill = bytes[..20].to_vec();
            for word in [
                0x5e0du16, 0x0100, 0x0037, 0x0280, 0x57f0, 0x0400, 0x6d00, 0x0482, 0x7dc6, 0x7dc6,
                0x7d02, 0x45c0, 0, 0, 0x4180, 5,
            ] {
                refill.extend_from_slice(&word.to_le_bytes());
            }
            refill[10] = 32;
            spec.files.push(("refill.tlf".into(), refill));
            let mut receive = bytes[..20].to_vec();
            for word in [
                0x0400u16, 0x6d00, 0x0482, 0x7dc8, 0x6dc0, 0x0400, 0x7d07, 0x57f0,
            ] {
                receive.extend_from_slice(&word.to_le_bytes());
            }
            spec.files.push(("receive.tlf".into(), receive));
            let mut miu = bytes[..20].to_vec();
            for word in [
                0x0400u16, 0x6d00, 0x0481, 0x7d18, 0x6d18, 0x0400, 0x7d07, 0x57f0,
            ] {
                miu.extend_from_slice(&word.to_le_bytes());
            }
            spec.files.push(("miu.tlf".into(), miu));
            let mut cru = bytes[..20].to_vec();
            for word in [
                0x0400u16, 0x6d00, 0x0481, 0x7d7e, 0x6d7e, 0x0400, 0x7d07, 0x57f0,
            ] {
                cru.extend_from_slice(&word.to_le_bytes());
            }
            spec.files.push(("cru.tlf".into(), cru));
            let mut sio = bytes[..20].to_vec();
            for word in [
                0x0400u16, 0x6d00, 0x0480, 0x7d56, 0x7d54, 0, 0, 0, 0, 0x6d58, 0x0400, 0x7d07,
                0x57f0,
            ] {
                sio.extend_from_slice(&word.to_le_bytes());
            }
            sio[10] = 26;
            spec.files.push(("sio.tlf".into(), sio));
            let mut ocem = bytes[..20].to_vec();
            for word in [
                0x0400u16, 0x6d00, 0x0480, 0x7d63, 0x6d63, 0x0400, 0x7d07, 0x57f0,
            ] {
                ocem.extend_from_slice(&word.to_le_bytes());
            }
            spec.files.push(("ocem.tlf".into(), ocem));
            let mut pmu = bytes[..20].to_vec();
            for word in [
                0x0400u16, 0x6d00, 0x0480, 0x7d90, 0x6d90, 0x0400, 0x7d07, 0x57f0,
            ] {
                pmu.extend_from_slice(&word.to_le_bytes());
            }
            spec.files.push(("pmu.tlf".into(), pmu));
            let mut jam = bytes[..20].to_vec();
            for word in [
                0x0400u16, 0x6d00, 0x0480, 0x7d18, 0x6d18, 0x0400, 0x7d07, 0x57f0,
            ] {
                jam.extend_from_slice(&word.to_le_bytes());
            }
            spec.files.push(("jam.tlf".into(), jam));
        }
        spec.arm9.entry = spec.arm9.ram;
        spec.arm7.entry = spec.arm7.ram;
        let mut rom = relift_nds_formats::synth::rom(&spec);
        if case == "embedded" {
            let start = usize::try_from(u32::from_le_bytes(rom[32..36].try_into().unwrap()))
                .unwrap()
                + 0x2a3;
            rom[start..start + bytes.len()].copy_from_slice(&bytes);
        }
        let p = crate::Project {
            rom,
            dsi: true,
            title: String::new(),
            slot1: Vec::new(),
            args: Vec::new(),
            image_id: [0; 32],
            dsi_content_id: (case == "mixed").then_some(0x1020_3040),
        };
        let parsed = relift_nds_formats::Rom::parse(&p.rom).unwrap();
        let files = Program {
            host: relift_nds::program::Host {
                dsi_content_id: p.dsi_content_id,
                ..relift_nds::program::Host::MAIN
            },
            title: case,
            units: &[],
            wasi: false,
            bundled: false,
        }
        .write(&dir, &parsed, &p)
        .unwrap();
        let manifest = std::fs::read_to_string(dir.join("teak_images.c")).unwrap();
        assert!(manifest.contains("teak.image.no-entry: teak.fetch.extension"));
        assert_eq!(
            files.iter().any(|p| p.ends_with("teak_0/table.c")),
            matches!(case, "mixed" | "dma" | "embedded")
        );
        if case == "embedded" {
            for name in ["ARM9+0x2a3", "ARM9i+0x1b", "overlay9[0]+0x1b"] {
                assert!(manifest.contains(name), "{name}: {manifest}");
            }
        } else if case == "mixed" {
            assert!(manifest.contains("FAT["));
        }
        assert_eq!(dir.join("teak_2/table.c").exists(), case == "dma");
        assert_eq!(dir.join("teak_3/table.c").exists(), case == "dma");
        assert_eq!(dir.join("teak_4/table.c").exists(), case == "dma");
        assert_eq!(dir.join("teak_5/table.c").exists(), case == "dma");
        assert_eq!(dir.join("teak_6/table.c").exists(), case == "dma");
        assert_eq!(dir.join("teak_7/table.c").exists(), case == "dma");
        assert_eq!(dir.join("teak_8/table.c").exists(), case == "dma");
        assert_eq!(dir.join("teak_9/table.c").exists(), case == "dma");
        assert_eq!(dir.join("teak_10/table.c").exists(), case == "dma");
        assert_eq!(dir.join("teak_11/table.c").exists(), case == "dma");
        assert_eq!(dir.join("teak_12/table.c").exists(), case == "dma");
        assert!(!dir.join("teak_13").exists());
        if matches!(case, "mixed" | "embedded") {
            let table = std::fs::read_to_string(dir.join("teak_1/table.c")).unwrap();
            assert!(table.contains("rl_nds_teak_1_pc_7"));
            let emitted = std::fs::read_to_string(dir.join("program.c")).unwrap();
            let expected = if case == "mixed" {
                "rl_nds_teak_images, .dsi_content_id = &(const uint32_t){0x10203040u}"
            } else {
                "rl_nds_teak_images, .dsi_content_id = NULL"
            };
            assert!(emitted.contains(expected), "{case}: {expected}");
        }
        assert!(!files.iter().any(|path| path.ends_with("unit.c")));
        #[cfg(target_os = "linux")]
        let status = relift_proc::command("bash")
            .arg("tests/teak.sh")
            .arg(&root)
            .arg(case)
            .args(files.iter().map(|p| p.strip_prefix(&root).unwrap()))
            .status()
            .unwrap();
        std::fs::remove_dir_all(root).unwrap();
        #[cfg(target_os = "linux")]
        assert!(status.success());
    }
}
