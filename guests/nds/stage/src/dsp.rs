use relift_stage::BoxError;
use std::collections::BTreeSet;
use std::fmt::Write;
use std::path::{Path, PathBuf};

pub(super) fn emit(dir: &Path, resources: &[&[u8]]) -> Result<Vec<PathBuf>, BoxError> {
    let images: BTreeSet<_> = resources
        .iter()
        .flat_map(|data| relift_nds_formats::tlf::discover(data))
        .collect();
    let mut files = Vec::new();
    let mut index = String::from("#include <relift/teak/dispatch.h>\n");
    let mut entries = String::new();
    for (k, words) in images.iter().enumerate() {
        let symbol = format!("rl_nds_teak_{k}");
        let image = relift_cpu_teak_frontend::prepare(&symbol, words, &[0])?;
        let opts = relift_emit::Options {
            unit_symbol: format!("{symbol}_unit"),
            ..Default::default()
        };
        let out = relift_emit::emit_blocks(&relift_cpu_teak_frontend::Teak, &image.blocks, &opts);
        if out.undefined != 0 {
            return Err("teak.image.undefined".into());
        }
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
        writeln!(index, "static const rl_teak_word {symbol}_code[] = {{")?;
        for (address, word) in words {
            writeln!(index, "    {{{address}, {word}}},")?;
        }
        writeln!(index, "}};")?;
        writeln!(
            entries,
            "    {{&{symbol}, {symbol}_code, {}}},",
            words.len()
        )?;
    }
    if !images.is_empty() {
        let dst = dir.join("teak_images.c");
        writeln!(
            index,
            "const rl_teak_upload rl_nds_teak_images[] = {{\n{entries}    {{0,0,0}}\n}};"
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
        let mut bytes = b"TLF0\0\x01\0\0\0\0\x10\0\0\0\0\0\x14\0\0\0".to_vec();
        for word in [
            0x0480u16, 0x6dc2, 0x7dc0, 0x0503, 0x7dcc, 0x0400, 0x7d07, 0x57f0,
        ] {
            bytes.extend_from_slice(&word.to_le_bytes());
        }
        let keep = std::env::var_os("RELIFT_NDS_TEAK_FIXTURE");
        let dir = keep.as_ref().map_or_else(
            || std::env::temp_dir().join(format!("rl-teak-{}", std::process::id())),
            PathBuf::from,
        );
        let files = emit(&dir, &[&bytes, &bytes]).unwrap();
        assert!(files.iter().any(|p| p.ends_with("teak_0/table.c")));
        assert!(!files.iter().any(|p| p.ends_with("unit.c")));
        let table = std::fs::read_to_string(dir.join("teak_0/table.c")).unwrap();
        assert!(table.contains("rl_nds_teak_0_pc_7"));
        assert!(!dir.join("teak_1").exists());
        if keep.is_none() {
            std::fs::remove_dir_all(dir).unwrap();
        }
    }
}
