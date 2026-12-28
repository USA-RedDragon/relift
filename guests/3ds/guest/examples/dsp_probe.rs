//! Emit an authored 3DSX's DSP programs for the runtime IPC test.

#[path = "../tests/dsp/upload.rs"]
mod fixture;

use relift_3ds::dsp::{components, registry};
use relift_3ds_formats::synth::{self, X3dsxSpec};
use std::{fs, path::PathBuf};

fn main() -> Result<(), Box<dyn std::error::Error>> {
    let dir = PathBuf::from(
        std::env::args_os()
            .nth(1)
            .ok_or("expected output directory")?,
    );
    let files = [
        ("standard.cdc", fixture::standard(1)),
        ("special.cdc", fixture::standard(3)),
        ("left.cdc", fixture::upload(0xf4)),
        ("right.cdc", fixture::upload(0x34)),
    ];
    let file = synth::x3dsx(&X3dsxSpec {
        code: vec![0xe12f_ff1e],
        romfs: Some(synth::romfs_level3(&files)),
        ..Default::default()
    });
    let images = components(&file)?;
    assert_eq!(images.len(), files.len());
    fs::write(dir.join("uploads.c"), registry(&images))?;
    let mut header = String::from("extern const rl_3ds_dsp rl_3ds_uploads[];\n");
    for (i, (_, bytes)) in files.iter().enumerate() {
        let data: Vec<_> = bytes.iter().map(u8::to_string).collect();
        header.push_str(&format!(
            "static const uint8_t upload_{i}[] = {{{}}};\n",
            data.join(",")
        ));
    }
    fs::write(dir.join("uploads.h"), header)?;
    for upload in images.values() {
        let Some(image) = &upload.program else {
            continue;
        };
        let out = dir.join(&upload.symbol);
        fs::create_dir_all(&out)?;
        fs::write(out.join("table.c"), &image.table)?;
        fs::write(out.join(relift_emit::PRELUDE_NAME), relift_emit::PRELUDE)?;
        let emitted = upload.emit();
        assert_eq!(emitted.undefined, 0);
        for f in emitted.files {
            fs::write(out.join(f.name), f.text)?;
        }
    }
    Ok(())
}
