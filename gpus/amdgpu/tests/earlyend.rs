use relift_gpu_amdgpu::lower::{CheckedSite, Options, Stage, lower_pixel_checked_images};

const END: u32 = 0xbf81_0000;
const BRANCH: usize = 10;
const USER: u32 = 1 << 30;

fn shader(wide: bool, count: u32, nonzero: bool) -> Vec<u32> {
    let [save, wqm, restore, clear] = if wide {
        [0xbe9e_047e, 0xbefe_0a7e, 0xbefe_041e, 0xbefe_0480]
    } else {
        [0xbe9e_037e, 0xbefe_097e, 0xbefe_031e, 0xbefe_0380]
    };
    let mut code = vec![
        save,
        wqm,
        0xf400_0600,
        0xfa00_0040,
        0xbf8c_c07f,
        0xf080_0f08,
        0x0082_0802,
        0xbf8c_0000,
        0xbf06_8018,
        restore,
        0xbf84_0000 | (u32::from(nonzero) << 16) | (2 * count + 2),
        0x7e18_0218,
    ];
    for target in (0..count).rev() {
        let vm = u32::from(target + 1 == count) << 12;
        let done = u32::from(target == 0) << 11;
        let component = |bit: u32| if target & bit != 0 { 10 } else { 8 };
        code.extend([
            0xf800_000f | vm | done | target << 4,
            u32::from_le_bytes([component(1), component(2), component(4), 12]),
        ]);
    }
    code.extend([END, clear, 0xf800_1800, 0, END]);
    code
}

fn compile(wide: bool, count: u32, code: &[u32]) -> Result<Vec<u32>, String> {
    let mut options = Options::graphics(Stage::Pixel, 20, 0x302);
    options.ps_live_inputs = Some(0x300);
    options.float_mode = 0xc0;
    options.ieee = false;
    options.wave64 = wide;
    options.color_format = 0x9999_9999 >> (4 * (8 - count));
    options.combined_sampler = true;
    let (module, sites) = lower_pixel_checked_images(code, &options, &[], &[[USER | 8, USER | 16]])
        .map_err(|error| error.to_string())?;
    assert_eq!(
        sites,
        [CheckedSite {
            root: 0,
            offset: 64,
            words: 1
        }]
    );
    Ok(module)
}

#[test]
fn checked_retired_mrt() {
    for wide in [true, false] {
        for count in 1..=8 {
            for nonzero in [true, false] {
                let code = shader(wide, count, nonzero);
                let module =
                    compile(wide, count, &code).expect("checked clear then disabled color");
                let mut packed = code;
                let exp = packed.len() - 3;
                packed[exp] |= 0x400;
                packed[exp + 1] = 0x0c0a_0908;
                let compressed =
                    compile(wide, count, &packed).expect("compressed retired color after clear");
                assert_eq!(module, compressed);
                if let Some(dir) = std::env::var_os("EARLYEND_DIR") {
                    let width = if wide { 64 } else { 32 };
                    let flag = u32::from(nonzero);
                    let path =
                        std::path::PathBuf::from(dir).join(format!("w{width}c{count}s{flag}.spv"));
                    let bytes = compressed
                        .iter()
                        .flat_map(|w| w.to_le_bytes())
                        .collect::<Vec<_>>();
                    relift_cache::write_if_changed(&path, &bytes).unwrap();
                }
            }
        }
    }
}

#[test]
fn checked_exit_must_export_or_retire() {
    for wide in [true, false] {
        let code = shader(wide, 2, true);
        let clear = code.len() - 4;
        let reject = |body: &[u32], why: &str| {
            let error = compile(wide, 2, body).unwrap_err();
            assert!(error.contains(why), "{why}: {error}");
        };
        let mut packed = code.clone();
        packed[clear + 1] |= 0x400;
        for bit in [0x1, 0x3, 0x10] {
            let mut bad = packed.clone();
            bad[clear + 1] |= bit;
            assert!(compile(wide, 2, &bad).is_err());
        }
        for bit in [0x800, 0x1000, 0x2000] {
            let mut bad = packed.clone();
            bad[clear + 1] ^= bit;
            reject(&bad, "needs sole VM DONE");
        }
        packed[clear] = 0xbf80_0000;
        reject(&packed, "without wave EXEC clear");
        let mut bad = code.clone();
        bad[BRANCH] += 1;
        reject(&bad, "without wave EXEC clear");
        let mut bad = code.clone();
        bad.insert(BRANCH, code[BRANCH] + 2);
        reject(&bad, "bypasses EXEC clear");
        let mut bad = code.clone();
        bad[clear] = if wide { 0xbefe_0380 } else { 0xbefe_0480 };
        reject(&bad, "without wave EXEC clear");
        for missing in [0x800, 0x1000] {
            let mut bad = code.clone();
            bad[clear + 1] ^= missing;
            reject(&bad, "needs sole VM DONE");
        }
        let mut bad = code.clone();
        bad[BRANCH + 2] &= !0x10;
        reject(&bad, "repeated");
        let mut bad = code.clone();
        bad[clear - 3] ^= 0x800;
        reject(&bad, "missing export DONE");
        let mut bad = code.clone();
        bad[BRANCH] += 3;
        assert!(compile(wide, 2, &bad).is_err());
        let mut bad = code.clone();
        bad[BRANCH - 2] = 0xbf80_0000;
        assert!(compile(wide, 2, &bad).is_err());
    }
}
