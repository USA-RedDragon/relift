use relift_gpu_amdgpu::lower::{CheckedSite, Options, Stage, lower_pixel_checked_images};

const USER: u32 = 1 << 30;
const START: [u32; 2] = [0xbe9e_047e, 0xbefe_0a7e];
const READ: [u32; 3] = [0xf400_0600, 0xfa00_0040, 0xbf8c_c07f];
const SAMPLE: [u32; 3] = [0xf080_0f08, 0x0082_0802, 0xbf8c_0000];
const GT: [u32; 2] = [0x7c09_00f9, 0x8686_0018];
const RESTORE: u32 = 0xbefe_041e;
const COLORS: [u32; 6] = [
    0x7e18_0218,
    0xf800_101f,
    0x0b08_090a,
    0xf800_080f,
    0x0b0c_0a08,
    0xbf81_0000,
];
const NULL: [u32; 3] = [0xf800_1890, 0, 0xbf81_0000];

fn compile(test: &[u32], branch: u32, colors: &[u32]) -> Result<Vec<u32>, String> {
    let mut options = Options::graphics(Stage::Pixel, 20, 0x302);
    options.ps_live_inputs = Some(0x300);
    options.float_mode = 0xc0;
    options.ieee = false;
    options.wave64 = true;
    options.color_format = 0x99;
    options.combined_sampler = true;
    let code = [
        &START[..],
        &READ,
        &SAMPLE,
        test,
        &[RESTORE, branch],
        colors,
        &NULL,
    ]
    .concat();
    let (module, sites) =
        lower_pixel_checked_images(&code, &options, &[], &[[USER | 8, USER | 16]])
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

#[test]
fn joined_image_null_mrt() {
    for (name, test, branch) in [
        ("vccz", &GT[..], 0xbf86_0006),
        ("vccnz", &GT[..], 0xbf87_0006),
        ("scc", &[0xbf06_8018][..], 0xbf85_0006),
    ] {
        let module = compile(test, branch, &COLORS).expect("checked image branch to null");
        if let Some(dir) = std::env::var_os("CHECKED_IMAGE_DIR") {
            let path = std::path::PathBuf::from(dir).join(format!("{name}.spv"));
            let bytes = module
                .iter()
                .flat_map(|w| w.to_le_bytes())
                .collect::<Vec<_>>();
            relift_cache::write_if_changed(&path, &bytes).unwrap();
        }
    }
}

#[test]
fn joined_image_stops() {
    let err = compile(&[0x7c02_04f2], 0xbf86_0006, &COLORS).unwrap_err();
    assert!(err.contains("checked wave vote"), "{err}");
    assert!(compile(&GT, 0xbf86_0005, &COLORS).is_err());
    assert!(compile(&[GT[0], GT[1], 0xbf80_0000], 0xbf86_0006, &COLORS).is_err());
    assert!(compile(&[], 0xbf85_0006, &COLORS).is_err());
    let mut duplicate = COLORS;
    duplicate[1] = 0xf800_100f;
    let err = compile(&GT, 0xbf86_0006, &duplicate).unwrap_err();
    assert!(err.contains("repeated"), "{err}");
}
