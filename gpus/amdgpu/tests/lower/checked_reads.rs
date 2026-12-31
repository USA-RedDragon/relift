use super::common::{env, spirv_val};
use relift_gpu_amdgpu::lower::{ABI_FAULT, ABI_WORDS, CheckedSite, Options, Stage, fault};
use relift_gpu_nv::spirv::op;
use relift_gpu_spvi::{Memory, group::run_workgroup, io_key};

const ABI: u64 = 0x10000;
const REQUEST: u64 = 0x20000;
const VIEW: u64 = 0x30000;
const COLOR: u64 = 0x40000;
const BASE: u32 = 0x1000;
const WORDS: [u32; 9] = [
    0xf400_0100,
    0xfa00_0000,
    0xf400_0140,
    0xfa00_0004,
    0xbf8c_c07f,
    0x7e08_0205,
    0xf800_180f,
    0x0404_0404,
    0xbf81_0000,
];

fn request(site: u32) -> [u32; 12] {
    let offset = site * 4;
    [1, 1, 13, 5, 0, site, 0, 7, offset, BASE + offset, 0, 1]
}

fn bytes(words: &[u32]) -> Vec<u8> {
    words.iter().flat_map(|v| v.to_le_bytes()).collect()
}

fn attempt(base: u32, extent: u32, length: usize, present: u32, fault: u32, missing: u32) {
    draw(&[base, 0], extent, length, present, fault, missing, false);
}

/// SPVI has no external boolean memory layout. Replace only the builtin
/// load with !false; keep the generated guards, addresses and stores.
fn force_helper(module: &mut [u32]) {
    let mut helper = None;
    let mut no = None;
    let mut loads = 0;
    let mut body = &mut module[5..];
    while let Some(&word) = body.first() {
        match word as u16 {
            42 => no = Some(body[2]),
            op::DECORATE if body[2] == 11 && body[3] == 23 => helper = Some(body[1]),
            op::LOAD if Some(body[3]) == helper => {
                assert_eq!(word >> 16, 4);
                body[0] = (4 << 16) | u32::from(op::LOGICAL_NOT);
                body[3] = no.expect("false constant");
                loads += 1;
            }
            _ => (),
        }
        body = &mut body[(word >> 16) as usize..];
    }
    assert_eq!(loads, 1);
}

fn draw(
    launch: &[u32],
    extent: u32,
    length: usize,
    present: u32,
    fault: u32,
    missing: u32,
    helper: bool,
) {
    let mut options = Options::graphics(Stage::Pixel, launch.len() as u32, 0x302);
    options.float_mode = 0xc0;
    options.ieee = false;
    options.wave64 = true;
    options.color_format = 9;
    let (mut module, count) = if launch.len() == 4 {
        let words = [
            0x8000_8400,
            0x8002_8402,
            0x8003_8403,
            0xf400_0200,
            0xfa00_0000,
            0xf400_0240,
            0x0400_0000,
            0xf400_0280,
            0x0600_0000,
            0xbf8c_c07f,
            0x7e08_0209,
        ];
        let code = [words.as_slice(), &WORDS[6..]].concat();
        let (module, plan) = CheckedSite::lower_math(&code, &options).unwrap();
        assert_eq!(plan[2], 3);
        (module, 3)
    } else {
        let (module, sites) = CheckedSite::lower_batch_v2(&WORDS, &options).unwrap();
        assert_eq!(sites.len(), 2);
        (module, 2)
    };
    if helper {
        force_helper(&mut module);
    }
    spirv_val(&module);
    let mut env = env();
    env.log_stores = true;
    env.uniforms.extend([
        ((1, 0), ABI),
        ((1, 1), 0x50000),
        ((1, 135), REQUEST),
        ((1, 136), VIEW),
    ]);
    env.io.insert(io_key(3, 0, false), COLOR);
    let mut abi = [0; ABI_WORDS as usize];
    abi[..launch.len()].copy_from_slice(launch);
    let mut requests = vec![0; 1 + 12 * count];
    requests[0] = 2;
    let mut view = [0; 89];
    view[..5].copy_from_slice(&[13, 5, 0, 7, extent]);
    for site in 0..count as u32 {
        if present & (1 << site) != 0 {
            let slot = 5 + 28 * site as usize;
            view[slot..slot + 12].copy_from_slice(&request(site));
            view[slot + 12] = 1f32.to_bits();
        }
    }
    let memory = Memory {
        regions: vec![
            (ABI, bytes(&abi)),
            (REQUEST, bytes(&requests)),
            (VIEW, bytes(&view[..length])),
            (COLOR, vec![0xac; 16]),
            (0x50000, vec![0; 4]),
        ],
    };
    let empty = Memory { regions: vec![] };
    let mut result = run_workgroup(&module, &env, &empty, memory, [1; 3], 1, 100_000).unwrap();
    let at = ABI + 4 * u64::from(ABI_FAULT);
    assert_eq!(result.mem.read(at, 4), u64::from(fault));
    assert_eq!(
        result.stores.iter().filter(|s| s.addr == at).count(),
        usize::from(fault != 0)
    );
    for site in 0..count as u32 {
        if missing & (1 << site) != 0 {
            let start = 1 + 12 * site as usize;
            requests[start..start + 12].copy_from_slice(&request(site));
        }
    }
    assert_eq!(result.mem.regions[1].1, bytes(&requests));
    if helper {
        assert!(result.stores.is_empty());
    }
    let expected = if !helper && fault == 0 && missing == 0 {
        bytes(&[1f32.to_bits(); 4])
    } else {
        vec![0xac; 16]
    };
    assert_eq!(result.mem.regions[3].1, expected);
}

#[test]
fn helper_never_publishes() {
    draw(&[BASE, 0], 8, 1, 0, 0, 0, true);
    draw(&[BASE, 0], 4, 61, 0, 0, 0, true);
    draw(&[BASE, 0], 8, 61, 0, 0, 0, true);
    draw(&[BASE, 0], 8, 61, 3, 0, 0, true);
}

#[test]
fn arithmetic_faults_after_miss() {
    for (a, b, fault) in [(1, 12, fault::MISALIGNED), (12, 1, fault::OUTSIDE)] {
        let launch = [BASE - 4, 0, a, b];
        draw(&launch, 12, 89, 0, fault, 1, false);
        draw(&launch, 12, 89, 0, 0, 0, true);
    }
}

#[test]
fn individual_read_faults() {
    attempt(BASE, 8, 1, 0, fault::RESOURCE, 0);
    attempt(0, 8, 61, 0, fault::WRAP, 0);
    attempt(BASE + 1, 8, 61, 0, fault::MISALIGNED, 0);
    attempt(BASE, 3, 61, 0, fault::OUTSIDE, 0);
}

#[test]
fn first_read_fault_wins() {
    attempt(BASE + 1, 3, 61, 0, fault::MISALIGNED, 0);
    attempt(0, 3, 33, 0, fault::WRAP, 0);
    attempt(BASE, 4, 61, 0, fault::OUTSIDE, 1);
    attempt(BASE, 8, 33, 0, fault::RESOURCE, 1);
}

#[test]
fn independent_misses_and_clean_retry() {
    attempt(BASE, 8, 61, 0, 0, 3);
    attempt(BASE, 8, 61, 1, 0, 2);
    attempt(BASE, 8, 61, 2, 0, 1);
    attempt(BASE, 8, 61, 3, 0, 0);
}
