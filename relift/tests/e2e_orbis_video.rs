//! Authored Jaguar program: clear a padded linear BGRA buffer and present it through PS4 VideoOut.
mod tiny;

use relift_orbis_formats::synth::{self, ImportSpec, Spec};

const WIDTH: u32 = 1920;
const HEIGHT: u32 = 1080;
const PITCH: u32 = 2048;

fn image() -> Vec<u8> {
    let attributes = 2 * synth::BASE as u32 + 0x4000;
    let addresses = attributes + 64;
    let status = attributes + 128;
    let pixels = attributes + 0x4000;
    let mut data = vec![0u8; (0x4000 + HEIGHT * PITCH * 4) as usize];
    for (word, value) in data
        .chunks_exact_mut(4)
        .zip([0x8000_0000, 1, 0, WIDTH, HEIGHT, PITCH])
    {
        word.copy_from_slice(&value.to_le_bytes());
    }
    data[40..64].fill(0xa5);
    data[64..72].copy_from_slice(&u64::from(pixels).to_le_bytes());
    let slots = 0x4000 + data.len() as u32;
    let call = |code: &mut Vec<u8>, index: u32| {
        code.extend([0xff, 0x15]);
        code.extend((slots + 8 * index - code.len() as u32 - 4).to_le_bytes());
    };
    let mut code = vec![0x53, 0xbf, 255, 0, 0, 0, 0x31, 0xf6, 0x31, 0xd2, 0x31, 0xc9];
    call(&mut code, 0);
    code.extend([0x89, 0xc3, 0x89, 0xdf, 0x31, 0xf6, 0xba]);
    code.extend(addresses.to_le_bytes());
    code.extend([0xb9, 1, 0, 0, 0, 0x41, 0xb8]);
    code.extend(attributes.to_le_bytes());
    call(&mut code, 1);
    code.push(0xbf);
    code.extend(pixels.to_le_bytes());
    code.extend([0xb8, 0, 0, 255, 255, 0xba]);
    code.extend(HEIGHT.to_le_bytes());
    let row = code.len();
    code.push(0xb9);
    code.extend(WIDTH.to_le_bytes());
    code.extend([0xf3, 0xab, 0x48, 0x81, 0xc7]);
    code.extend(((PITCH - WIDTH) * 4).to_le_bytes());
    code.extend([0xff, 0xca, 0x75]);
    code.push((row as isize - code.len() as isize - 1) as u8);
    code.extend([0x89, 0xdf, 0x31, 0xf6, 0xba, 1, 0, 0, 0, 0xb9, 42, 0, 0, 0]);
    call(&mut code, 2);
    let poll = code.len();
    code.extend([0x89, 0xdf, 0xbe]);
    code.extend(status.to_le_bytes());
    call(&mut code, 3);
    code.extend([0x83, 0x3c, 0x25]);
    code.extend((status + 24).to_le_bytes());
    code.extend([42, 0x75]);
    code.push((poll as isize - code.len() as isize - 1) as u8);
    code.push(0xbf);
    code.extend(3_000_000u32.to_le_bytes());
    call(&mut code, 6);
    code.extend([0x89, 0xdf]);
    call(&mut code, 4);
    code.extend([0x89, 0xc7]);
    call(&mut code, 5);
    code.extend([0x5b, 0xc3]);
    let library = |name: &str, id, funcs: &[&str]| ImportSpec {
        library: name.into(),
        library_id: id,
        module: name.into(),
        module_id: id,
        funcs: funcs.iter().map(|s| (*s).into()).collect(),
    };
    synth::build_split(
        &Spec {
            code,
            imports: vec![
                library(
                    "libSceVideoOut",
                    1,
                    &[
                        "sceVideoOutOpen",
                        "sceVideoOutRegisterBuffers",
                        "sceVideoOutSubmitFlip",
                        "sceVideoOutGetFlipStatus",
                        "sceVideoOutClose",
                    ],
                ),
                library("libkernel", 2, &["_exit", "sceKernelUsleep"]),
            ],
            ..Spec::default()
        },
        &data,
    )
}

#[test]
fn ps4_linear_clear() {
    let root = tiny::scratch("ps4-clear");
    let project = root.join("game");
    let capture = root.join("capture");
    std::fs::create_dir_all(&project).unwrap();
    std::fs::create_dir_all(&capture).unwrap();
    let input = root.join("eboot.bin");
    std::fs::write(&input, image()).unwrap();
    let cache = root.join("cache");
    for args in [
        vec!["import", input.to_str().unwrap()],
        vec!["build"],
        vec!["run"],
    ] {
        let mut cmd = vec!["--cache-dir", cache.to_str().unwrap(), "-j", "4"];
        cmd.extend(args);
        let out = tiny::relift_env(
            &project,
            &cmd,
            &[
                ("RELIFT_VIDEO", "offscreen"),
                ("RELIFT_PICTURE_FILTER", "integer"),
                ("RELIFT_UPSCALER", "off"),
                ("RELIFT_PRESENT_CAPTURE", capture.to_str().unwrap()),
            ],
        );
        let log = String::from_utf8_lossy(&out.stderr);
        assert!(
            out.status.success(),
            "{cmd:?}: {log}{}",
            String::from_utf8_lossy(&out.stdout)
        );
        if cmd.last() == Some(&"run") {
            eprintln!("{log}");
        }
    }
    let file = std::fs::File::open(capture.join("present-000001-d000001.png")).unwrap();
    let mut reader = png::Decoder::new(std::io::BufReader::new(file))
        .read_info()
        .unwrap();
    let mut bytes = vec![0; reader.output_buffer_size().unwrap()];
    let frame = reader.next_frame(&mut bytes).unwrap();
    assert_eq!((frame.width, frame.height), (WIDTH, HEIGHT));
    let bad = bytes[..frame.buffer_size()]
        .chunks_exact(frame.color_type.samples())
        .filter(|p| p[..3] != [255, 0, 0])
        .count();
    eprintln!("PS4 VideoOut capture: {WIDTH}x{HEIGHT}, {bad} RGB pixel mismatches");
    assert_eq!(bad, 0, "non-red pixels");
    std::fs::remove_dir_all(root).unwrap();
}
