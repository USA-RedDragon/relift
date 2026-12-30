use super::{ImportSpec, Spec, build, rip, synth, tiny, unsupported};
use std::io::Write;
use std::os::fd::OwnedFd;
use std::os::unix::net::UnixStream;
use std::process::Stdio;
use std::sync::{
    Arc,
    atomic::{AtomicU8, Ordering},
};

const DATA: u32 = 0x804000;
const FRAME: u32 = DATA + 0x10000;
const GOT: i32 = 0x1408000;
const FRAME_COUNT: u8 = 4;
const ACK: u32 = DATA + 0x340;

fn words(data: &mut [u8], at: usize, values: &[u32]) {
    for (out, value) in data[at..].as_chunks_mut::<4>().0.iter_mut().zip(values) {
        out.copy_from_slice(&value.to_le_bytes());
    }
}

fn shader(data: &mut [u8], at: usize, stage: u8, regs: &[u32], ctx: &[u32], code: &[u32]) {
    let size = u32::try_from(std::mem::size_of_val(code)).unwrap();
    words(data, at - 264, &[256, size]);
    let h = &mut data[at - 256..];
    h[..8].copy_from_slice(b"1234\x18\0\0\0");
    words(h, 24, &[72, 0, 112, 0]);
    words(h, 68, &[size]);
    h[90] = stage;
    h[92] = 4;
    words(h, 96, ctx);
    words(h, 144, regs);
    words(h, 256, code);
}

fn image() -> Vec<u8> {
    let mut data = vec![0; 0x1400000 + 0x4000];
    shader(
        &mut data,
        0x2000,
        2,
        &[0x48, 0, 0x49, 0, 0x4a, 0x8f0000, 0x4b, 0],
        &[0x1c3, 4, 0x207, 0, 0x1b1, 0x80, 1, 0, 2, 0, 3, 0],
        &[
            0x36020081, 0x2c040081, 0x4c020280, 0x4c040480, 0x360202ff, 0xffc00000, 0x360404ff,
            0xffc00000, 0x3a0202f3, 0x3a0404f3, 0x7e060280, 0x7e0802f2, 0xf80008cf, 0x04030201,
            0xbf810000,
        ],
    );
    shader(
        &mut data,
        0x2200,
        1,
        &[8, 0, 9, 0, 10, 0x8f0000, 11, 8],
        &[
            0x1b3, 0, 0x1b4, 0, 0x1c4, 0, 0x1b8, 0, 0x1c5, 9, 0x1b6, 0x8000,
        ],
        &[
            0x7e000200, 0x7e020201, 0x7e040202, 0x7e060203, 0xf800180f, 0x03020100, 0xbf810000,
        ],
    );
    let commands = [
        0xc0002f00,
        1,
        0xc0017a00,
        0x10000242,
        4,
        0xc0047600,
        0x48,
        (DATA + 0x2000) >> 8,
        0,
        0x8f0000,
        0,
        0xc0047600,
        8,
        (DATA + 0x2200) >> 8,
        0,
        0x8f0000,
        8,
        0xc0047600,
        12,
        0x3f800000,
        0,
        0x3f800000,
        0x3f800000,
        0xc0016900,
        0x1c3,
        4,
        0xc0016900,
        0x1b1,
        0x80,
        0xc0016900,
        0x2d5,
        1 << 23,
        0xc0016900,
        0x1b6,
        1 << 15,
        0xc0016900,
        0x1c5,
        9,
        0xc0036900,
        0x204,
        1 << 19,
        0,
        0x43f,
        0xc0066900,
        0x10f,
        0x41000000,
        0x41000000,
        0x41000000,
        0x41000000,
        0x3f800000,
        0,
        0xc0026900,
        12,
        0,
        0x100010,
        0xc0026900,
        0x81,
        0x80000000,
        0x100010,
        0xc0026900,
        0x90,
        0x80000000,
        0x100010,
        0xc0016900,
        0x202,
        0xcc0010,
        0xc0026900,
        0x8e,
        15,
        15,
        0xc0016900,
        0x318,
        (DATA + 0x5000) >> 8,
        0xc0016900,
        0x31c,
        10 << 2,
        0xc0016900,
        0x3b0,
        (15 << 14) | 15,
        0xc0016900,
        0x3b8,
        1 << 24,
        0xc0012d00,
        3,
        2,
    ];
    words(&mut data, 0x400, &commands);
    words(&mut data, 0x180, &[FRAME]);
    words(&mut data, 0x1a0, &[FRAME + 0xa00000]);
    words(
        &mut data,
        0x380,
        &[DATA + 0x400, 0, u32::try_from(commands.len()).unwrap()],
    );
    for i in 0..1024 {
        let mut offset = 0;
        for (bit, mask) in [1, 2, 32, 64, 2176, 512, 4, 8, 16, 1088]
            .into_iter()
            .enumerate()
        {
            if i & (1 << bit) != 0 {
                offset ^= mask;
            }
        }
        words(&mut data, 0x3000 + i * 4, &[offset]);
    }
    let worker = [
        0x48, 0x83, 0xec, 24, 0x31, 0xc0, 0x48, 0x89, 4, 0x24, 0x48, 0x89, 0x44, 0x24, 8,
    ];
    let call = |code: &mut Vec<u8>, slot: i32| rip(code, &[0xff, 0x15], GOT + 8 * slot);
    let args = |code: &mut Vec<u8>, values: &[u32]| {
        for (i, (op, value)) in [0xbf, 0xbe, 0xba, 0xb9, 0xb8, 0xb9]
            .into_iter()
            .zip(values)
            .enumerate()
        {
            if i >= 4 {
                code.push(0x41);
            }
            code.push(op);
            code.extend(value.to_le_bytes());
        }
    };
    let mut code = Vec::new();
    args(&mut code, &[DATA + 0x300, 0, DATA - 0x4000 + 128, 0, 0]);
    call(&mut code, 8);
    code.extend([0x85, 0xc0, 0x74, 2, 15, 11]);
    args(&mut code, &[0, DATA + 0x310]);
    rip(&mut code, &[0x48, 0x8b, 0x3d], 0x4300);
    call(&mut code, 9);
    code.extend([0x85, 0xc0, 0x74, 2, 15, 11]);
    rip(&mut code, &[0x8b, 0x3d], 0x4310);
    call(&mut code, 7);
    code.resize(128, 0xcc);
    code.extend(worker);
    args(&mut code, &[255, 0, 0, 0]);
    call(&mut code, 0);
    code.extend([0x41, 0x89, 0xc4]);
    args(&mut code, &[DATA + 0x100, 0, 0, 1920, 1080, 0]);
    code.extend([0x48, 0xbe]);
    code.extend(0x8000000022000000_u64.to_le_bytes());
    call(&mut code, 1);
    args(&mut code, &[0, 0, 2, DATA + 0x180, 2, DATA + 0x100]);
    code.extend([0x44, 0x89, 0xe7]);
    call(&mut code, 2);
    for frame in 1..=FRAME_COUNT {
        let frame_no = u32::from(frame);
        let index = (frame_no - 1) & 1;
        code.extend([0xc7, 4, 0x25]);
        code.extend((DATA + 0x44c).to_le_bytes());
        code.extend(((1 - index) * 0x3f800000).to_le_bytes());
        args(&mut code, &[DATA + 0x380]);
        call(&mut code, 6);
        code.extend([0x31, 0xc9]);
        let start = code.len();
        for (op, addr) in [
            ([0x8b, 0x14, 0x8d], DATA + 0x3000),
            ([0x8b, 4, 0x8d], DATA + 0x5000),
            ([0x89, 4, 0x95], FRAME + index * 0xa00000),
        ] {
            code.extend(op);
            code.extend(addr.to_le_bytes());
        }
        code.extend([0xff, 0xc1, 0x81, 0xf9, 0, 4, 0, 0, 0x72]);
        code.push(0u8.wrapping_sub(u8::try_from(code.len() + 1 - start).unwrap()));
        args(&mut code, &[0, 2 + index, 1, frame_no]);
        code.extend([0x44, 0x89, 0xe7]);
        call(&mut code, 3);
        let wait = code.len();
        code.extend([0x44, 0x89, 0xe7]);
        call(&mut code, 4);
        args(&mut code, &[0, DATA + 0x200]);
        code.extend([0x44, 0x89, 0xe7]);
        call(&mut code, 5);
        rip(&mut code, &[0x81, 0x3d], 0x4200 - 4);
        code.extend(frame_no.to_le_bytes());
        code.push(0x75);
        code.push(0u8.wrapping_sub(u8::try_from(code.len() + 1 - wait).unwrap()));
        for (offset, value) in [(0x4218, frame_no), (0x4238, index + 2)] {
            rip(&mut code, &[0x81, 0x3d], offset - 4);
            code.extend(value.to_le_bytes());
            code.extend([0x74, 2, 15, 11]);
        }
        args(&mut code, &[0, ACK, 1]);
        call(&mut code, 10);
        code.extend([0x83, 0xf8, 1, 0x74, 2, 15, 11]);
        code.extend([0x80, 0x3c, 0x25]);
        code.extend(ACK.to_le_bytes());
        code.extend([frame, 0x74, 2, 15, 11]);
    }
    code.extend([0xb8, 37, 0, 0, 0, 0x48, 0x83, 0xc4, 24, 0xc3]);
    let imports = |lib: &str, id, funcs: &[&str]| ImportSpec {
        library: lib.into(),
        library_id: id,
        module: lib.into(),
        module_id: id,
        funcs: funcs.iter().map(|f| (*f).into()).collect(),
    };
    synth::build_split(
        &Spec {
            code,
            ps5_tags: true,
            imports: vec![
                imports(
                    "libSceVideoOut",
                    2,
                    &[
                        "sceVideoOutOpen",
                        "sceVideoOutSetBufferAttribute2",
                        "sceVideoOutRegisterBuffers2",
                        "sceVideoOutSubmitFlip",
                        "sceVideoOutWaitVblank",
                        "sceVideoOutGetFlipStatus",
                    ],
                ),
                imports("libSceAgcDriver", 3, &["sceAgcDriverSubmitDcb"]),
                imports(
                    "libkernel",
                    4,
                    &["_exit", "scePthreadCreate", "scePthreadJoin", "_read"],
                ),
            ],
            ..Spec::default()
        },
        &data,
    )
}

fn lavapipe() -> Option<std::path::PathBuf> {
    ["VK_DRIVER_FILES", "VK_ICD_FILENAMES"]
        .into_iter()
        .filter_map(std::env::var_os)
        .map(std::path::PathBuf::from)
        .chain([
            "/usr/share/vulkan/icd.d/lvp_icd.json".into(),
            "/usr/share/vulkan/icd.d/lvp_icd.x86_64.json".into(),
        ])
        .find(|p| {
            p.is_absolute()
                && matches!(
                    p.file_name().and_then(|n| n.to_str()),
                    Some("lvp_icd.json" | "lvp_icd.x86_64.json")
                )
                && p.is_file()
        })
}

#[test]
fn whole_draw() {
    let root = tiny::scratch("ps5-whole-draw");
    let (dir, built) = build(&root, "draw", &image(), "whole");
    assert!(built.status.success(), "{built:?}");
    let catalog = dir.join("ps5-shaders.v1");
    assert!(catalog.is_file(), "missing whole-image shader checkpoint");
    let original = std::fs::read(&catalog).unwrap();
    let source = dir.join("c/native.c");
    let exe = dir.join("draw");
    let clean = std::fs::read(&source).unwrap();
    let linked = std::fs::read(&exe).unwrap();
    for corrupt in [false, true] {
        if corrupt {
            let mut damaged = original.clone();
            *damaged.last_mut().unwrap() ^= 1;
            relift_cache::write_if_changed(&catalog, &damaged).unwrap();
        }
        std::fs::remove_file(&source).unwrap();
        std::fs::remove_file(&exe).unwrap();
        let (_, rebuilt) = build(&root, "draw", &image(), "whole");
        assert!(rebuilt.status.success(), "{rebuilt:?}");
        let logged = [&rebuilt.stderr, &rebuilt.stdout]
            .iter()
            .any(|s| String::from_utf8_lossy(s).contains("PS5 shader catalog cached"));
        assert_eq!(logged, !corrupt, "{rebuilt:?}");
        assert!(std::fs::read(&catalog).unwrap() == original);
        assert!(std::fs::read(&source).unwrap() == clean);
        assert!(std::fs::read(&exe).unwrap() == linked);
    }
    let Some(icd) = lavapipe() else {
        std::fs::remove_dir_all(root).unwrap();
        relift_build::skip_test("whole_draw requires Mesa lavapipe");
        return;
    };
    let capture = root.join("capture");
    std::fs::create_dir_all(&capture).unwrap();
    let (guest_input, mut capture_ack) = UnixStream::pair().unwrap();
    let prefix = format!(
        "[relift info present] present.capture {}/present-",
        capture.display()
    );
    let awaiting = Arc::new(AtomicU8::new(1));
    let progress = Arc::clone(&awaiting);
    let out = tiny::deadline::child_output_with_stderr(
        relift_proc::command(dir.join("draw"))
            .current_dir(root.join("draw"))
            .stdin(Stdio::from(OwnedFd::from(guest_input)))
            .env("VK_DRIVER_FILES", &icd)
            .env("VK_ICD_FILENAMES", icd)
            .env("VK_LOADER_LAYERS_DISABLE", "~implicit~")
            .env("RELIFT_VIDEO", "offscreen")
            .env("RELIFT_PICTURE_FILTER", "integer")
            .env("RELIFT_UPSCALER", "off")
            .env("RELIFT_PRESENT_CAPTURE", &capture)
            .env("RELIFT_LOG", "info")
            .args(["--relift-set", "picture.aa=off"]),
        std::time::Duration::from_secs(30),
        move |line| {
            let next = progress.load(Ordering::Relaxed);
            if next <= FRAME_COUNT
                && let Some(capture) = String::from_utf8_lossy(line).strip_prefix(&prefix)
                && let Some((path, _)) = capture.split_once(": draw ")
                && path.ends_with(&format!("-d{next:06}.png"))
            {
                capture_ack.write_all(&[next])?;
                progress.store(next + 1, Ordering::Relaxed);
            }
            Ok(())
        },
    )
    .unwrap_or_else(|err| match awaiting.load(Ordering::Relaxed) {
        next if next <= FRAME_COUNT => panic!("frame {next}: {err}"),
        _ => panic!("guest exit after frame {FRAME_COUNT}: {err}"),
    });
    if !unsupported(&out) {
        assert_eq!(out.status.code(), Some(37), "{out:?} {built:?}");
        let mut files: Vec<_> = std::fs::read_dir(&capture)
            .unwrap()
            .map(|file| file.unwrap().path())
            .filter(|p| p.extension().is_some_and(|s| s == "png"))
            .collect();
        files.sort();
        assert_eq!(files.len(), usize::from(FRAME_COUNT));
        for (seq, path) in files.iter().enumerate() {
            let f = std::fs::File::open(path).unwrap();
            let mut reader = png::Decoder::new(std::io::BufReader::new(f))
                .read_info()
                .unwrap();
            let mut bytes = vec![0; reader.output_buffer_size().unwrap()];
            let frame = reader.next_frame(&mut bytes).unwrap();
            assert_eq!((frame.width, frame.height), (1920, 1080));
            for (i, p) in bytes[..frame.buffer_size()]
                .chunks_exact(frame.color_type.samples())
                .enumerate()
            {
                let expected = if i % 1920 < 16 && i / 1920 < 16 {
                    [if seq % 2 == 0 { 255 } else { 0 }, 0, 255]
                } else {
                    [0; 3]
                };
                assert_eq!(p[..3], expected, "pixel {i}");
            }
        }
        eprintln!("whole_draw: verified four alternating 1920x1080 guest frames");
    }
    std::fs::remove_dir_all(root).unwrap();
}
