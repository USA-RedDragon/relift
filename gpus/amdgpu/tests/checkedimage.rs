use relift_gpu_amdgpu::lower::{
    CheckedSite, FrozenLoad, Options, Stage, lower_pixel_checked_images,
};
use relift_gpu_nv::spirv::op;

const USER: u32 = 1 << 30;
const PAIR: [u32; 2] = [USER | 8, USER | 16];
const START: [u32; 2] = [0xbe9e_047e, 0xbefe_0a7e];
const READ: [u32; 3] = [0xf400_0600, 0xfa00_0040, 0xbf8c_c07f];
const BEFORE: [u32; 3] = [0xf09c_0f08, 0x0082_0402, 0xbf8c_0000];
const AFTER: [u32; 3] = [0xf080_0f08, 0x0082_0802, 0xbf8c_0000];
const END: [u32; 5] = [
    0xbefe_041e,
    0x7e18_0218,
    0xf800_180f,
    0x0b0c_0a04,
    0xbf81_0000,
];

fn compile(code: &[u32], loads: &[FrozenLoad], pairs: &[[u32; 2]]) -> Result<Vec<u32>, String> {
    compile_launch(code, loads, pairs, 0x302)
}

fn compile_launch(
    code: &[u32],
    loads: &[FrozenLoad],
    pairs: &[[u32; 2]],
    addr: u32,
) -> Result<Vec<u32>, String> {
    let mut options = Options::graphics(Stage::Pixel, if loads.is_empty() { 20 } else { 2 }, addr);
    options.ps_live_inputs = Some(addr & 0x4700);
    options.float_mode = 0xc0;
    options.ieee = false;
    options.wave64 = true;
    options.color_format = 9;
    options.combined_sampler = true;
    let (module, sites) = lower_pixel_checked_images(code, &options, loads, pairs)
        .map_err(|error| error.to_string())?;
    assert_eq!(
        sites,
        [CheckedSite {
            root: 0,
            offset: 64,
            words: 1,
        }]
    );
    Ok(module)
}

fn capture(name: &str, module: &[u32], expected: &[u16]) {
    let mut body = &module[5..];
    let mut ops = Vec::new();
    while let Some(&word) = body.first() {
        let op = word as u16;
        if expected.contains(&op) {
            ops.push(op);
        }
        body = &body[(word >> 16) as usize..];
    }
    assert_eq!(ops, expected);
    if let Some(dir) = std::env::var_os("CHECKED_IMAGE_DIR") {
        let path = std::path::PathBuf::from(dir).join(format!("{name}.spv"));
        let bytes = module
            .iter()
            .flat_map(|w| w.to_le_bytes())
            .collect::<Vec<_>>();
        relift_cache::write_if_changed(&path, &bytes).unwrap();
    }
}

#[test]
fn checked_samples_straddle_read() {
    let code = [&START[..], &BEFORE, &READ, &AFTER, &END].concat();
    let module = compile(&code, &[], &[PAIR; 2]).expect("launch images around a checked read");
    let expected = [
        op::IMAGE_SAMPLE_EXPLICIT_LOD,
        op::ATOMIC_COMPARE_EXCHANGE,
        op::IMAGE_SAMPLE_IMPLICIT_LOD,
    ];
    capture("launch", &module, &expected);
    let prefix = [
        0xf40c_0200,
        0xfa00_0000,
        0xf408_0400,
        0xfa00_0020,
        0xbf8c_c07f,
    ];
    let code = [&prefix[..], &code].concat();
    let mut loads = [
        FrozenLoad {
            site: 0,
            dst: 8,
            words: 8,
            offset: 0,
            guarded: false,
        },
        FrozenLoad {
            site: 1,
            dst: 16,
            words: 4,
            offset: 8,
            guarded: false,
        },
    ];
    let pairs = [[0, 8]; 2];
    let module = compile(&code, &loads, &pairs).expect("immutable prefix images");
    capture("frozen", &module, &expected);
    loads[1].offset += 1;
    assert!(compile(&code, &loads, &pairs).is_err());
}

#[test]
fn checked_image_sample_mask() {
    let mut end = END;
    end[3] = 0x0d0c_0a04;
    let code = [&START[..], &[0x7e1a_0d04], &BEFORE, &READ, &AFTER, &end].concat();
    let module = compile_launch(&code, &[], &[PAIR; 2], 0x4302).unwrap();
    let mut body = &module[5..];
    let mut helpers = 0;
    let mut masks = 0;
    while let Some(&word) = body.first() {
        let (i, rest) = body.split_at((word >> 16) as usize);
        if word as u16 == op::DECORATE && i[2] == 11 {
            helpers += usize::from(i[3] == 23);
            masks += usize::from(i[3] == 20);
        }
        body = rest;
    }
    assert_eq!(masks, 1);
    assert_eq!(helpers, 1, "duplicate HelperInvocation declaration");
    capture("mask", &module, &[op::IMAGE_SAMPLE_IMPLICIT_LOD]);
}

#[test]
fn checked_image_uniform_paths() {
    let skip = [0xbe98_0380, 0xbf06_8000, 0xbf84_0003];
    let code = [&START[..], &BEFORE, &skip, &READ, &AFTER, &END].concat();
    let module = compile(&code, &[], &[PAIR; 2]).expect("uniform bypass of checked read");
    capture("skip", &module, &[op::ATOMIC_COMPARE_EXCHANGE]);
    let init = [0xbe9a_0385];
    let latch = [0x809a_811a, 0xbf07_821a, 0xbf85_fff7];
    let code = [&START[..], &BEFORE, &init, &READ, &AFTER, &latch, &END].concat();
    let module = compile(&code, &[], &[PAIR; 2]).expect("uniform loop revisits checked read");
    capture(
        "cycle",
        &module,
        &[op::LOOP_MERGE, op::ATOMIC_COMPARE_EXCHANGE],
    );
}

fn late_reads(rank: u32, count: usize) -> Vec<u32> {
    let mut code = [&START[..], &[0xbe99_0380, 0xbe9a_0385]].concat();
    let head = code.len();
    code.extend(BEFORE);
    code.extend(AFTER);
    for _ in 1..count {
        code.extend(READ);
    }
    code.extend([0xbf06_801a | (rank << 8), 0xbf84_0003]);
    code.extend([0xf400_0640, 0xfa00_0044, READ[2]]);
    code.extend([0x809a_811a, 0xbf07_821a]);
    let back = i16::try_from(code.len() + 1 - head).unwrap();
    code.push(0xbf85_0000 | u32::from((-back) as u16));
    let mut end = END;
    end[1] = 0x7e18_0219;
    code.extend(end);
    code
}

fn late_options() -> Options {
    let mut options = Options::graphics(Stage::Pixel, 20, 0x302);
    options.ps_live_inputs = Some(0x300);
    options.float_mode = 0xc0;
    options.ieee = false;
    options.wave64 = true;
    options.color_format = 9;
    options.combined_sampler = true;
    options
}

#[test]
fn checked_image_late_loop_reads() {
    let options = late_options();
    for (name, rank) in [("later", 4), ("bypass", 6)] {
        let code = late_reads(rank, 2);
        let (module, sites) = lower_pixel_checked_images(&code, &options, &[], &[PAIR; 2])
            .expect("checked loop demand after image and branch");
        assert_eq!(
            sites,
            [64, 68].map(|offset| CheckedSite {
                root: 0,
                offset,
                words: 1,
            })
        );
        capture(
            name,
            &module,
            &[
                op::LOOP_MERGE,
                op::IMAGE_SAMPLE_EXPLICIT_LOD,
                op::IMAGE_SAMPLE_IMPLICIT_LOD,
                op::ATOMIC_COMPARE_EXCHANGE,
                op::ATOMIC_COMPARE_EXCHANGE,
            ],
        );
        let (math, table) = CheckedSite::lower_image_math(&code, &options, &[PAIR; 2]).unwrap();
        assert_eq!(table[2], 2);
        capture(
            &format!("{name}_math"),
            &math,
            &[op::ATOMIC_COMPARE_EXCHANGE; 2],
        );
    }
}

#[test]
fn checked_image_late_loop_limits() {
    let options = late_options();
    let lower = |code: &[u32]| lower_pixel_checked_images(code, &options, &[], &[PAIR; 2]);
    lower(&late_reads(4, 32)).expect("last refill");
    let error = lower(&late_reads(4, 33)).unwrap_err();
    assert!(error.to_string().contains("checked loop refill budget"));
    let mut code = late_reads(4, 2);
    let second = code.iter().position(|&w| w == 0xf400_0640).unwrap();
    code[second + 2] = 0xbf80_0000;
    let error = lower(&code).unwrap_err();
    assert!(error.to_string().contains("pending") || error.to_string().contains("LGKM"));
    code[second + 2] = READ[2];
    code[second + 1] = (26 << 25) | 68;
    let error = CheckedSite::lower_image_math(&code, &options, &[PAIR; 2]).unwrap_err();
    assert!(error.to_string().contains("checked math recurrence"));
}

#[test]
fn checked_image_late_descriptor_and_snapshot() {
    let mut options = late_options();
    options.user_sgprs = 2;
    let prefix = [0xf410_0200, 0xfa00_0000, READ[2]];
    let code = [&prefix[..], &late_reads(4, 2)].concat();
    let pixel = relift_gpu_amdgpu::lower::lower_pixel_checked_descriptors(&code, &options)
        .expect("one immutable descriptor producer");
    assert_eq!(pixel.sites.len(), 3);
    assert_eq!(pixel.descriptors.len(), 2);
    let frozen = FrozenLoad {
        site: 0,
        dst: 8,
        words: 16,
        offset: 0,
        guarded: false,
    };
    let error = lower_pixel_checked_images(&code, &options, &[frozen], &[[0, 8]; 2]).unwrap_err();
    assert!(
        error
            .to_string()
            .contains("image loop scalar read after control or image")
    );
}

#[test]
fn checked_gather_and_fetch() {
    let zero = [0x7e04_0280, 0x7e06_0280];
    let gather = [0xf100_0108, 0x0082_0402, 0xbf8c_0000];
    let fetch = [0xf000_0f08, 0x0002_0802, 0xbf8c_0000];
    let code = [&START[..], &zero, &READ, &gather, &fetch, &END].concat();
    let module = compile(&code, &[], &[PAIR, [PAIR[0], u32::MAX]]).unwrap();
    capture(
        "fetch",
        &module,
        &[
            op::ATOMIC_COMPARE_EXCHANGE,
            op::IMAGE_GATHER,
            op::IMAGE_FETCH,
        ],
    );
    assert!(compile(&code, &[], &[PAIR; 2]).is_err());
}

#[test]
fn checked_descriptor_and_coverage_stops() {
    let code = [&START[..], &BEFORE, &READ, &AFTER, &END].concat();
    let mut null = code.clone();
    null[13] = 0xf800_1890;
    let err = compile(&null, &[], &[PAIR; 2]).unwrap_err();
    assert!(err.contains("checked image null export"), "{err}");
    for dst in [8, 15, 16, 19] {
        let mut bad = code.clone();
        bad[5] = 0xf400_0000 | dst << 6;
        let err = compile(&bad, &[], &[PAIR; 2]).unwrap_err();
        assert!(err.contains("descriptor from checked read"), "{err}");
    }
    for (index, value) in [(1, 0xbf80_0000), (5, 0xf400_0000), (10, 0xbf80_0000)] {
        let mut bad = code.clone();
        bad[index] = value;
        assert!(compile(&bad, &[], &[PAIR; 2]).is_err());
    }
    for pair in [[8, 16], [USER | 4, USER | 16], [1 << 31, USER | 16]] {
        assert!(compile(&code, &[], &[pair; 2]).is_err());
    }
}
