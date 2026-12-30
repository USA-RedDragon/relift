use relift_gpu_amdgpu::lower::{CheckedSite, Options, Stage, lower_pixel_checked};
use relift_gpu_nv::spirv::op;

const LOAD: [u32; 3] = [0xf400_0100, 0xfa00_3ffc, 0xbf8c_c07f];
const END: [u32; 4] = [0x7e08_0204, 0xf800_180f, 0x0404_0404, 0xbf81_0000];

fn compile(words: &[u32]) -> Result<(Vec<u32>, Vec<CheckedSite>), String> {
    let mut options = Options::graphics(Stage::Pixel, 2, 0x302);
    options.float_mode = 0xc0;
    options.ieee = false;
    options.wave64 = true;
    options.color_format = 9;
    lower_pixel_checked(words, &options).map_err(|e| e.to_string())
}

#[test]
fn discard_compares_raw_register_bits() {
    let guarded = [
        &[0x7c22_04ff, 2f32.to_bits(), 0xbf88_0007][..],
        &LOAD,
        &END,
        &[0xf800_1890, 0, 0xbf81_0000],
    ]
    .concat();
    let (module, _) = compile(&guarded).unwrap();
    let mut body = &module[5..];
    let mut floats = vec![false; module[3] as usize];
    let mut f32_type = None;
    let mut compared = false;
    while let Some(&w) = body.first() {
        let (i, rest) = body.split_at((w >> 16) as usize);
        body = rest;
        match w as u16 {
            op::TYPE_FLOAT if i[2] == 32 => f32_type = Some(i[1]),
            op::CONSTANT | op::BITCAST | op::LOAD if Some(i[1]) == f32_type => {
                floats[i[2] as usize] = true;
            }
            op::BITWISE_AND => {
                for &arg in &i[3..] {
                    assert!(!floats[arg as usize], "float passed to integer flush");
                }
            }
            op::F_ORD_LESS_THAN => {
                assert!(floats[i[3] as usize] && floats[i[4] as usize]);
                compared = true;
            }
            _ => (),
        }
    }
    assert!(compared);
}

fn capture(name: &str, words: &[u32]) -> Vec<CheckedSite> {
    let (module, sites) = compile(words).unwrap();
    let mut body = &module[5..];
    let mut ops = Vec::new();
    while let Some(&w) = body.first() {
        ops.push(w as u16);
        body = &body[(w >> 16) as usize..];
    }
    assert!(ops.contains(&op::KILL));
    assert!(ops.contains(&op::ARRAY_LENGTH));
    assert_eq!(ops.contains(&op::LOOP_MERGE), name == "loop");
    assert_eq!(
        ops.iter()
            .filter(|&&o| o == op::ATOMIC_COMPARE_EXCHANGE)
            .count(),
        sites.len()
    );
    if let Some(dir) = std::env::var_os("CHECKED_DRAW_DIR") {
        let path = std::path::PathBuf::from(dir).join(format!("{name}.spv"));
        relift_cache::write_if_changed(
            &path,
            &module
                .iter()
                .flat_map(|w| w.to_le_bytes())
                .collect::<Vec<_>>(),
        )
        .unwrap();
    }
    sites
}

#[test]
fn checked_visits() {
    let first = CheckedSite {
        root: 0,
        offset: 0x3ffc,
        words: 1,
    };
    for size in 0..=4 {
        let words = 1 << size;
        let mut program = [LOAD.as_slice(), &END].concat();
        program[0] |= size << 18;
        program[3] += words - 1;
        let offset = 0x4000 - words * 4;
        program[1] = 0xfa00_0000 | offset;
        assert_eq!(
            capture(&format!("width{words}"), &program),
            [CheckedSite {
                offset,
                words,
                ..first
            }]
        );
    }
    let two = [
        LOAD.as_slice(),
        &[0xf400_0140, 0xfa00_4000, 0xbf8c_c07f, 0x7e0a_0205],
        &[END[0], END[1], 0x0404_0504, END[3]],
    ]
    .concat();
    assert_eq!(
        capture("two", &two),
        [
            first,
            CheckedSite {
                offset: 0x4000,
                ..first
            }
        ]
    );
    let counted = [
        &[0xbe86_0385][..],
        &LOAD,
        &[0x8086_8106, 0xbf07_8206, 0xbf85_fffa],
        &END,
    ]
    .concat();
    assert_eq!(capture("loop", &counted), [first]);
    for (name, threshold) in [("discard", 2f32), ("retired", 8f32)] {
        let guarded = [
            &[0x7c22_04ff, threshold.to_bits(), 0xbf88_0007][..],
            &LOAD,
            &END,
            &[0xf800_1890, 0, 0xbf81_0000],
        ]
        .concat();
        assert_eq!(capture(name, &guarded), [first]);
    }
}

#[test]
fn checked_rejects_unproved_reads() {
    let words = [LOAD.as_slice(), &LOAD, &END].concat();
    for (index, bad, stop) in [
        (3, 0xf400_0102, "dependent or multiple roots"),
        (4, 0x0800_0000, "dependent or dynamic offset"),
        (4, 0xfa00_0001, "pointer load controls"),
        (3, 0xf420_0100, "buffer descriptor"),
        (0, 0xf400_0000, "overwritten root"),
        (5, 0xbf80_0000, "LGKM completion"),
    ] {
        let mut altered = words.clone();
        altered[index] = bad;
        let err = compile(&altered).unwrap_err();
        assert!(err.contains(stop), "{stop}: {err}");
    }
}
