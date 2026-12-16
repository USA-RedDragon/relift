use super::tiny;
use nod::common::Format;
use nod::read::DiscReader;
use nod::write::{DiscWriter, FormatOptions};
use std::fs;
use std::io::Cursor;
use std::path::Path;

/// Give TGC a user area and a file beyond its 1 MiB system header.
fn fixture() -> Vec<u8> {
    let mut image = super::disc();
    image.resize(0x20_0000, 0);
    let mut put = |at: usize, value: u32| image[at..at + 4].copy_from_slice(&value.to_be_bytes());
    put(0x428, 32);
    put(0x42c, 32);
    put(0x434, 0x18_0000);
    put(0x438, 0x8_0000);
    put(0x4808, 2);
    put(0x4810, 0x18_0000);
    put(0x4814, 4);
    image[0x4818..0x481c].copy_from_slice(b"data");
    image[0x18_0000..0x18_0004].copy_from_slice(b"test");
    image
}

fn convert(image: &[u8], format: Format, path: &Path) {
    let source =
        DiscReader::new_from_non_cloneable_read(Cursor::new(image.to_vec()), &Default::default())
            .expect("ISO");
    let writer = DiscWriter::new(source, &FormatOptions::new(format)).expect("writer");
    let mut out = Vec::new();
    let finish = writer
        .process(
            |bytes, _, _| {
                out.extend_from_slice(&bytes);
                Ok(())
            },
            &Default::default(),
        )
        .expect("convert");
    out[..finish.header.len()].copy_from_slice(&finish.header);
    relift_cache::write_if_changed(path, &out).expect("container");
}

#[test]
fn import_containers() {
    for (format, extension) in [
        (Format::Rvz, "rvz"),
        (Format::Wia, "wia"),
        (Format::Ciso, "ciso"),
        (Format::Wbfs, "wbfs"),
        (Format::Gcz, "gcz"),
        (Format::Tgc, "tgc"),
    ] {
        let root = tiny::scratch(&format!("gc-{extension}"));
        let project = root.join("sample");
        fs::create_dir_all(&project).expect("project");
        let path = root.join("disc").with_extension(extension);
        let image = fixture();
        convert(&image, format, &path);
        let cache = root.join("cache");
        let result = tiny::relift(
            &project,
            &[
                "--cache-dir",
                &cache.display().to_string(),
                "import",
                &path.display().to_string(),
            ],
        );
        assert!(
            result.status.success(),
            "{format}: {}",
            String::from_utf8_lossy(&result.stderr)
        );
        let imported = cache.join("projects/sample/import");
        let decoded = fs::read(imported.join("disc.iso")).expect("disc");
        assert_eq!(decoded.len(), image.len(), "{format}");
        if format == Format::Tgc {
            // TGC regenerates unused sectors, so compare system data and the file.
            assert!(decoded[..0x5000] == image[..0x5000], "{format}");
            assert_eq!(&decoded[0x18_0000..0x18_0004], b"test");
        } else {
            assert!(decoded == image, "{format}");
        }
        assert_eq!(
            fs::read(imported.join("main.dol")).expect("DOL"),
            &image[0x4000..0x4104],
            "{format}"
        );
        assert_eq!(
            fs::read(imported.join("apploader.img")).expect("apploader"),
            &image[0x2440..0x24c0],
            "{format}"
        );
        fs::remove_dir_all(root).expect("cleanup");
    }
}
