//! The E32 reader against ngage-toolchain's MIT dumper
//! (`python/ngage/e32image.py`): both parse the same synthetic image and
//! must agree field for field, and the dumper's own checks must pass. The
//! multi-bitmap reader against its MIT writer (`python/ngage/png2mbm.py`):
//! a synthetic image written compressed and uncompressed must decode to
//! the same pixels. Runs only when `RELIFT_NGAGE_TOOLCHAIN` names a checkout of the
//! toolchain; skipped otherwise, so not in CI.

use relift_symbian_formats::e32::{E32Builder, E32Image};
use relift_symbian_formats::mbm::{Compression, DisplayMode, Mbm};
use std::path::PathBuf;

const SCRIPT: &str = r#"
import json, sys
sys.path.insert(0, sys.argv[1])
from ngage import e32image as E
buf = open(sys.argv[2], "rb").read()
img = E.parse(buf)
h = img["header"]
print(json.dumps({
    "header": h,
    "imports": img["imports"],
    "code_relocs": img["code_relocs"],
    "data_relocs": img["data_relocs"],
    "problems": E.verify(buf),
}, sort_keys=True))
"#;

fn image() -> Vec<u8> {
    let code_base = 0x1000_0000u32;
    let mut text = vec![0u8; 0x1100];
    for off in [4usize, 8, 0x1004] {
        text[off..off + 4].copy_from_slice(&(code_base + 0x10).to_le_bytes());
    }
    let mut b = E32Builder::new([0x1000_0079, 0x1000_39CE, 0x1000_0F00]);
    b.text = text;
    b.data = (code_base + 0x20).to_le_bytes().to_vec();
    b.bss_size = 0x40;
    b.entry = 0x10;
    b.code_base = code_base;
    b.data_base = 0x0040_0000;
    b.flags = 0x01;
    b.imports = vec![
        ("EUSER".to_string(), vec![5, 1, 300]),
        ("AVKON".to_string(), vec![12]),
    ];
    b.exports = vec![0x0, 0x20];
    b.code_relocs = vec![0x04, 0x08, 0x1004];
    b.data_relocs = vec![0x0];
    b.time = 0x00E0_1234_5678_9ABC;
    b.build()
}

fn field(v: &str, key: &str) -> i64 {
    let at = v
        .find(&format!("\"{key}\": "))
        .unwrap_or_else(|| panic!("{key} in {v}"));
    let rest = &v[at + key.len() + 4..];
    let end = rest.find([',', '}']).expect("end");
    rest[..end].trim().parse().expect("number")
}

#[test]
fn the_reader_agrees_with_the_ngage_toolchain_dumper() {
    let Some(root) = std::env::var_os("RELIFT_NGAGE_TOOLCHAIN").map(PathBuf::from) else {
        eprintln!("RELIFT_NGAGE_TOOLCHAIN is not set: skipped");
        return;
    };
    let bytes = image();
    let tmp = std::env::var_os("TMPDIR").map_or_else(std::env::temp_dir, PathBuf::from);
    let dir = tmp.join(format!("relift-symbian-oracle-{}", std::process::id()));
    std::fs::create_dir_all(&dir).expect("scratch");
    let file = dir.join("image.app");
    relift_cache::write_if_changed(&file, &bytes).expect("write");
    let out = relift_proc::command("python3")
        .arg("-I")
        .arg("-c")
        .arg(SCRIPT)
        .arg(root.join("python"))
        .arg(&file)
        .current_dir(&dir)
        .output()
        .expect("python3 runs");
    std::fs::remove_dir_all(&dir).expect("cleanup");
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let v = String::from_utf8(out.stdout).expect("utf-8");
    let img = E32Image::parse(&bytes).expect("parses");
    let h = &img.header;
    let expect: [(&str, i64); 31] = [
        ("uid1", h.uids[0].into()),
        ("uid2", h.uids[1].into()),
        ("uid3", h.uids[2].into()),
        ("check", h.uid_check.into()),
        ("signature", h.signature.into()),
        ("cpu", h.cpu.raw().into()),
        ("checksum_code", h.code_checksum.into()),
        ("checksum_data", h.data_checksum.into()),
        ("ver_major", h.version.0.into()),
        ("ver_minor", h.version.1.into()),
        ("ver_build", h.version.2.into()),
        ("time", h.time as i64),
        ("flags", h.flags.0.into()),
        ("code_size", h.code_size.into()),
        ("data_size", h.data_size.into()),
        ("heap_min", h.heap_min.into()),
        ("heap_max", h.heap_max.into()),
        ("stack", h.stack.into()),
        ("bss_size", h.bss_size.into()),
        ("entry", h.entry.into()),
        ("code_base", h.code_base.into()),
        ("data_base", h.data_base.into()),
        ("dll_ref_count", h.dll_ref_count.into()),
        ("export_dir_offset", h.export_dir_offset.into()),
        ("export_count", h.export_count.into()),
        ("text_size", h.text_size.into()),
        ("code_offset", h.code_offset.into()),
        ("data_offset", h.data_offset.into()),
        ("import_offset", h.import_offset.into()),
        ("code_reloc_offset", h.code_reloc_offset.into()),
        ("data_reloc_offset", h.data_reloc_offset.into()),
    ];
    for (key, ours) in expect {
        assert_eq!(field(&v, key), ours, "{key}");
    }
    assert!(
        v.contains("\"imports\": [[\"EUSER\", [5, 1, 300]], [\"AVKON\", [12]]]"),
        "{v}"
    );
    let relocs: Vec<String> = img
        .code_relocs
        .iter()
        .map(|r| format!("[{}, 3]", r.offset))
        .collect();
    assert!(
        v.contains(&format!("\"code_relocs\": [{}]", relocs.join(", "))),
        "{v}"
    );
    assert!(v.contains("\"data_relocs\": [[0, 3]]"), "{v}");
    assert!(v.contains("\"problems\": []"), "{v}");
    img.check_iat().expect("iat");
}

const MBM_SCRIPT: &str = r#"
import sys
sys.path.insert(0, sys.argv[1])
from ngage import png2mbm as M
w, h = 37, 23
img = []
for y in range(h):
    row = []
    for x in range(w):
        a = 0 if (x + y) % 11 == 0 else 255
        if x < 20:
            row.append((200, 40, 10, a))
        else:
            row.append(((x * 7) & 255, (y * 13) & 255, ((x ^ y) * 5) & 255, a))
    img.append(row)
for name, packed in (("packed.mbm", True), ("plain.mbm", False)):
    bms = [M.encode_bitmap(w, h, 24, M.color_bitmap(w, h, img, 128), packed),
           M.encode_bitmap(w, h, 8, M.mask_bitmap(w, h, img, 128), packed)]
    open(name, "wb").write(M.build_mbm(bms))
"#;

#[test]
fn the_reader_decodes_what_the_ngage_toolchain_writer_writes() {
    let Some(root) = std::env::var_os("RELIFT_NGAGE_TOOLCHAIN").map(PathBuf::from) else {
        eprintln!("RELIFT_NGAGE_TOOLCHAIN is not set: skipped");
        return;
    };
    let root = std::fs::canonicalize(&root).expect("toolchain path");
    let tmp = std::env::var_os("TMPDIR").map_or_else(std::env::temp_dir, PathBuf::from);
    let dir = tmp.join(format!("relift-symbian-mbm-oracle-{}", std::process::id()));
    std::fs::create_dir_all(&dir).expect("scratch");
    let out = relift_proc::command("python3")
        .arg("-I")
        .arg("-c")
        .arg(MBM_SCRIPT)
        .arg(root.join("python"))
        .current_dir(&dir)
        .output()
        .expect("python3 runs");
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let packed = std::fs::read(dir.join("packed.mbm")).expect("packed");
    let plain = std::fs::read(dir.join("plain.mbm")).expect("plain");
    std::fs::remove_dir_all(&dir).expect("cleanup");
    let packed = Mbm::parse(&packed).expect("packed parses");
    let plain = Mbm::parse(&plain).expect("plain parses");
    assert_eq!(packed.bitmaps.len(), 2);
    assert_eq!(packed.bitmaps[0].mode, DisplayMode::Color16M);
    assert_eq!(packed.bitmaps[0].compression, Compression::TwentyFourBitRle);
    assert_eq!(packed.bitmaps[1].mode, DisplayMode::Color256);
    assert_eq!(packed.bitmaps[1].compression, Compression::ByteRle);
    for (a, b) in packed.bitmaps.iter().zip(&plain.bitmaps) {
        assert_eq!(b.compression, Compression::None);
        assert_eq!(a.header.width, 37);
        assert_eq!(a.header.twips_height, 46);
        assert_eq!(a.rgba().expect("packed"), b.rgba().expect("plain"));
    }
    let colour = plain.bitmaps[0].rgba().expect("colour");
    assert_eq!(&colour[4..8], &[200, 40, 10, 255]);
    assert_eq!(&colour[0..4], &[255, 255, 255, 255]);
    let px = (22 * 37 + 30) * 4;
    assert_eq!(&colour[px..px + 4], &[210, 30, (8 * 5) as u8, 255]);
    let mask = plain.bitmaps[1].rgba().expect("mask");
    assert_eq!(&mask[0..8], &[255, 255, 255, 255, 0, 0, 0, 255]);
}
