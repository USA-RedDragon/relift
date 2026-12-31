use relift_gpu_amdgpu::lower::{CheckedSite, Options, Stage, lower_pixel_checked};
use relift_gpu_nv::spirv::op;

const A: [u32; 2] = [0xf400_0100, 0xfa00_0000];
const B: [u32; 2] = [0xf400_0140, 0xfa00_0004];
const C: [u32; 2] = [0xf400_0180, 0xfa00_0008];
const D: [u32; 2] = [0xf400_01c0, 0xfa00_000c];
const WAIT: u32 = 0xbf8c_c07f;
const END: [u32; 6] = [
    WAIT,
    0x7e08_0204,
    0x7e0a_0205,
    0xf800_180f,
    0x0504_0504,
    0xbf81_0000,
];

fn options() -> Options {
    let mut options = Options::graphics(Stage::Pixel, 2, 0x302);
    options.float_mode = 0xc0;
    options.ieee = false;
    options.wave64 = true;
    options.color_format = 9;
    options
}

fn capture(name: &str, words: &[u32], count: usize, first_run: usize) {
    let (old, sites) = lower_pixel_checked(words, &options()).unwrap();
    let (module, batch) = CheckedSite::lower_batch_v2(words, &options()).unwrap();
    assert_eq!(sites, batch);
    assert_eq!(sites.len(), count);
    for (prefix, code, expected) in [("single", old, 1), ("batch", module, first_run)] {
        if let Some(dir) = std::env::var_os("CHECKED_DRAW_DIR") {
            let path = std::path::PathBuf::from(dir).join(format!("{prefix}_{name}.spv"));
            let bytes = code
                .iter()
                .flat_map(|w| w.to_le_bytes())
                .collect::<Vec<_>>();
            relift_cache::write_if_changed(&path, &bytes).unwrap();
        }
        let mut body = &code[5..];
        let mut constants = vec![None; code[3] as usize];
        let mut view = None;
        let mut claims = Vec::new();
        let mut first = None;
        let mut access = vec![None; code[3] as usize];
        while let Some(&w) = body.first() {
            let (i, rest) = body.split_at((w >> 16) as usize);
            body = rest;
            match w as u16 {
                op::CONSTANT => constants[i[2] as usize] = Some(i[3]),
                op::DECORATE if i[2..] == [33, 136] => view = Some(i[1]),
                op::ACCESS_CHAIN if i.len() == 6 => {
                    let index = constants[i[5] as usize];
                    access[i[2] as usize] = index;
                    if Some(i[3]) == view && index == Some(17) {
                        first.get_or_insert(claims.len());
                    }
                }
                op::ATOMIC_COMPARE_EXCHANGE => claims.push(access[i[3] as usize].unwrap()),
                _ => (),
            }
        }
        assert_eq!(
            first,
            Some(expected),
            "{name}: issue boundary before first payload"
        );
        assert_eq!(claims.len(), count);
        claims.sort_unstable();
        for (site, offset) in claims.into_iter().enumerate() {
            assert_eq!(
                offset,
                if prefix == "batch" {
                    1 + 12 * site as u32
                } else {
                    0
                }
            );
        }
    }
}

#[test]
fn contiguous_reads() {
    let two = [A.as_slice(), &B, &END].concat();
    capture("two", &two, 2, 2);
    let four = [
        A.as_slice(),
        &B,
        &C,
        &D,
        &[
            WAIT,
            0x7e08_0204,
            0x7e0a_0205,
            0x7e0c_0206,
            0x7e0e_0207,
            0xf800_180f,
            0x0706_0504,
            0xbf81_0000,
        ],
    ]
    .concat();
    capture("four", &four, 4, 4);
    let guarded = [
        &[0x7c22_04ff, 1f32.to_bits(), 0xbf88_0000 | two.len() as u32][..],
        &two,
        &[0xf800_1890, 0, 0xbf81_0000],
    ]
    .concat();
    capture("helpers", &guarded, 2, 2);
}

#[test]
fn dependent_third() {
    let words = [
        A.as_slice(),
        &B,
        &[WAIT, 0xbf06_8004, 0xbf85_0002],
        &C,
        &END,
    ]
    .concat();
    capture("dependent", &words, 3, 2);
}

#[test]
fn wait_and_join() {
    capture("wait", &[A.as_slice(), &[WAIT], &B, &END].concat(), 2, 1);
    let join = [
        A.as_slice(),
        &[WAIT, 0xbf06_8004, 0xbf85_0002],
        &C,
        &B,
        &END,
    ]
    .concat();
    capture("join", &join, 3, 1);
}

#[test]
fn no_dependent_address_or_pending_overwrite() {
    for (third, why) in [
        ([C[0] | 2, C[1]], "dependent or multiple roots"),
        ([C[0], 0x0800_0000], "dependent or dynamic offset"),
        (A, "pending scalar overwrite"),
    ] {
        let words = [A.as_slice(), &B, &third, &END].concat();
        let err = CheckedSite::lower_batch_v2(&words, &options()).unwrap_err();
        assert!(err.to_string().contains(why), "{err}");
    }
}

fn loads(count: usize, group: usize) -> Vec<u32> {
    let mut words = Vec::new();
    for i in 0..count {
        if i > 0 && i.is_multiple_of(group) {
            words.push(WAIT);
        }
        words.extend([A[0] + (((i % group) as u32) << 6), A[1] + 4 * i as u32]);
    }
    let last = 4 + ((count - 1) % group) as u32;
    words.extend([
        WAIT,
        0x7e08_0200 | last,
        0xf800_180f,
        0x0404_0404,
        0xbf81_0000,
    ]);
    words
}

#[test]
fn batch_crosses_old_limit() {
    let words = loads(34, 32);
    let err = lower_pixel_checked(&words, &options()).unwrap_err();
    assert!(err.to_string().contains("checked site limit"), "{err}");
    let (_, sites) = CheckedSite::lower_batch_v2(&words, &options()).expect("batch site 33");
    assert_eq!(sites[33].offset, 132);
    let (_, catalog) = CheckedSite::lower_catalog(&words, &options()).unwrap();
    assert_eq!(sites, catalog);
    let short = loads(33, 32);
    assert_eq!(
        CheckedSite::lower_catalog(&short, &options()).unwrap(),
        lower_pixel_checked(&short, &options()).unwrap()
    );
}

#[test]
fn batch_attempt_budget() {
    let mut words = Vec::new();
    for _ in 0..32 {
        words.extend([A[0] | (4 << 18), A[1], WAIT]);
    }
    words.extend(END);
    let (_, sites) = CheckedSite::lower_batch_v2(&words, &options()).unwrap();
    assert_eq!(sites.len(), 32);
    assert!(sites.iter().all(|site| site.words == 16));
    words.splice(0..0, [A[0], A[1], WAIT]);
    let (_, sites) = CheckedSite::lower_batch_v2(&words, &options()).expect("33 independent runs");
    assert_eq!(sites.len(), 33);
}

#[test]
fn checked_read_exit_budget() {
    let cases = [33usize, 128, 384].map(|n| [(n, false), (n, true)]);
    for (n, math) in cases.into_iter().flatten() {
        let mut words = loads(n, 32);
        let module = if math {
            words.insert(0, 0x8000_8400);
            assert!(CheckedSite::lower_roots(&words, &options()).is_err());
            let (module, plan) = CheckedSite::lower_math(&words, &options()).unwrap();
            assert_eq!(plan[2] as usize, n);
            module
        } else {
            let (module, sites) = CheckedSite::lower_batch_v2(&words, &options()).unwrap();
            assert_eq!(sites.len(), n);
            module
        };
        let mut body = &module[5..];
        let mut helper = None;
        let mut flags = Vec::new();
        let mut helper_edges = Vec::new();
        let mut label = 0;
        let mut helper_exit = false;
        let mut exits = 0;
        let mut claims = 0;
        let mut instructions = 0;
        while let Some(&word) = body.first() {
            match word as u16 {
                op::DECORATE if body[2] == 11 && body[3] == 23 => helper = Some(body[1]),
                op::LOAD if Some(body[3]) == helper => flags.push(body[2]),
                op::LOGICAL_NOT if flags.contains(&body[3]) => flags.push(body[2]),
                op::BRANCH_CONDITIONAL if flags.contains(&body[1]) => {
                    helper_edges.extend_from_slice(&body[2..4]);
                }
                op::LABEL => label = body[1],
                op::KILL => {
                    helper_exit |= helper_edges.contains(&label);
                    exits += 1;
                }
                op::ATOMIC_COMPARE_EXCHANGE => claims += 1,
                _ => (),
            }
            body = &body[(word >> 16) as usize..];
            instructions += 1;
        }
        println!("math={math} sites={n} ops={instructions} exits={exits} claims={claims}");
        assert!(!flags.is_empty());
        assert_eq!(claims, n);
        assert_eq!(exits, 2 + n.div_ceil(32), "checked read exit budget: {n}");
        assert!(!helper_exit, "helper-only exit");
    }
}

#[test]
fn batch_site_boundaries() {
    for n in [33, 34, 64, 65, 128, 256, 384] {
        let words = loads(n, 32);
        let start = std::time::Instant::now();
        let (module, sites) = CheckedSite::lower_batch_v2(&words, &options()).unwrap();
        let elapsed = start.elapsed();
        assert_eq!(sites.len(), n);
        for (i, site) in sites.iter().enumerate() {
            assert_eq!((site.root, site.offset, site.words), (0, 4 * i as u32, 1));
        }
        if let Some(dir) = std::env::var_os("CHECKED_LIMIT_DIR") {
            let path = std::path::PathBuf::from(dir).join(format!("batch_{n}.spv"));
            let bytes = module
                .iter()
                .flat_map(|w| w.to_le_bytes())
                .collect::<Vec<_>>();
            println!("sites={n} bytes={} lower={elapsed:?}", bytes.len());
            relift_cache::write_if_changed(&path, &bytes).unwrap();
        }
    }
    let err = CheckedSite::lower_batch_v2(&loads(385, 32), &options()).unwrap_err();
    assert!(err.to_string().contains("checked site limit"), "{err}");
}

#[test]
fn independent_runs() {
    for n in [33, 384] {
        let words = loads(n, 1);
        let (module, sites) = CheckedSite::lower_batch_v2(&words, &options()).expect("plain runs");
        assert_eq!(sites.len(), n);
        if n == 33 {
            assert_eq!(
                CheckedSite::lower_catalog(&words, &options()).unwrap(),
                lower_pixel_checked(&words, &options()).unwrap()
            );
        } else {
            assert_eq!(
                CheckedSite::lower_catalog(&words, &options()).unwrap().0,
                module
            );
        }
        let mut body = &module[5..];
        let mut exits = 0;
        let mut claims = 0;
        while let Some(&word) = body.first() {
            match word as u16 {
                op::KILL => exits += 1,
                op::ATOMIC_COMPARE_EXCHANGE => claims += 1,
                _ => (),
            }
            body = &body[(word >> 16) as usize..];
        }
        assert_eq!(exits, n + 2);
        assert_eq!(claims, n);
        save_runs(&format!("runs_{n}"), &module);
    }
}

#[test]
fn bypass_runs() {
    let mut words = loads(34, 1);
    words.splice(0..0, [0xbf02_8000, 0xbf85_0063]);
    let (module, sites) = CheckedSite::lower_catalog(&words, &options()).expect("skipped runs");
    assert_eq!(sites.len(), 34);
    assert_eq!(sites[33].offset, 132);
    save_runs("bypass", &module);
}

fn save_runs(name: &str, module: &[u32]) {
    if let Some(dir) = std::env::var_os("CHECKED_RUN_DIR") {
        let path = std::path::PathBuf::from(dir).join(format!("{name}.spv"));
        let bytes = module
            .iter()
            .flat_map(|w| w.to_le_bytes())
            .collect::<Vec<_>>();
        relift_cache::write_if_changed(&path, &bytes).unwrap();
    }
}
