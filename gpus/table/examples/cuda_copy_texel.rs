use relift_gpu_table::{hex, pack::Programs, sha256, translate};
use std::{env, fs, path::PathBuf};

fn instruction(op: u32, fields: &[(u32, u32, u128)]) -> [u8; 16] {
    let mut word = u128::from(op) | (7 << 12) | (7 << 110) | (7 << 113);
    for &(offset, bits, value) in fields {
        let mask = (1u128 << bits) - 1;
        word = (word & !(mask << offset)) | ((value & mask) << offset);
    }
    word.to_le_bytes()
}

fn kernel() -> Vec<u8> {
    let mut code = Vec::new();
    for r in 8..12 {
        code.extend(instruction(0x802, &[(16, 8, r), (72, 4, 15)]));
    }
    code.extend(instruction(
        0xb66,
        &[
            (16, 8, 16),
            (24, 8, 8),
            (32, 8, 10),
            (40, 14, 0x160 / 4),
            (64, 8, 18),
            (61, 3, 1),
            (72, 4, 15),
            (81, 3, 7),
            (84, 3, 1),
            (87, 3, 1),
        ],
    ));
    code.extend(instruction(
        0xb9b,
        &[
            (24, 8, 8),
            (32, 8, 16),
            (40, 14, 0x168 / 4),
            (61, 3, 3),
            (72, 4, 15),
            (84, 3, 1),
        ],
    ));
    code.extend(instruction(0x94d, &[(87, 3, 7)]));
    code.extend(instruction(
        0x947,
        &[(34, 48, 0xffff_ffff_fffc), (87, 3, 7)],
    ));
    code
}

fn main() {
    let mut args = env::args_os().skip(1);
    let dir = PathBuf::from(args.next().expect("fixture directory"));
    let device = fs::read(args.next().expect("device.json")).expect("device capabilities");
    let scan = dir.join("scan");
    fs::create_dir_all(scan.join("programs")).unwrap();
    let code = kernel();
    let key = hex(&sha256(&code));
    relift_cache::write_if_changed(&scan.join("programs").join(format!("{key}.bin")), &code)
        .unwrap();
    let kernels = serde_json::json!([{ "name": "cuda_copy_texel", "program": key, "shared": 0 }]);
    relift_cache::write_if_changed(&scan.join("kernels.json"), kernels.to_string().as_bytes())
        .unwrap();
    let built = translate(
        &Programs::dir(&scan).unwrap(),
        Some(&device),
        &dir,
        1,
        &|_, _| true,
    )
    .unwrap();
    assert_eq!(built.translated, 1, "{:?}", built.refused);
    relift_cache::write_if_changed(&dir.join("kernel.key"), key.as_bytes()).unwrap();
}
