use relift_gpu_amdgpu::lower::{Options, PixelAot, PixelLimits, Stage, lower_pixel_aot};

const WAIT: u32 = 0xbf8c_0000;

fn program(mode: u32) -> Vec<u32> {
    let mut words = vec![0x7e08_0204, 0x7e0a_0205];
    for (opcode, offset, dst) in [(8u32, 0u32, 8u32), (9, 1, 9), (10, 2, 10), (11, 2, 4)] {
        words.extend([
            0xe000_0000 | opcode << 18 | mode << 12 | offset,
            0x0600_0004 | dst << 8,
        ]);
    }
    words.push(WAIT);
    for v in [8u32, 9, 10, 4] {
        words.push(0x7e00_0b00 | v << 17 | v);
    }
    words.extend([0xf800_180f, 0x040a_0908, 0xbf81_0000]);
    words
}

fn compile(words: &[u32], wave64: bool) -> Result<PixelAot, String> {
    let options = Options {
        wave64,
        color_format: 9,
        float_mode: 0xc0,
        ieee: false,
        dx10_clamp: Some(true),
        ..Options::graphics(Stage::Pixel, 8, 0x302)
    };
    let limits = PixelLimits {
        ranges: 1,
        slots: 0,
        fuel: 8,
    };
    lower_pixel_aot(words, &options, 0, limits).map_err(|e| e.to_string())
}

#[test]
fn subword_modes() {
    for width in [32, 64] {
        for mode in 0..4 {
            let p = compile(&program(mode), width == 64).expect("PIX1 subword family");
            assert_eq!(p.sites.len(), 4);
            assert!(p.sites.iter().all(|s| s.kind == 2 && s.dwords == 1));
            assert!(!p.math_bank && !p.barycentric);
            if let Some(dir) = std::env::var_os("PIXBUFFER_DIR") {
                let path = std::path::PathBuf::from(dir).join(format!("{width}-{mode}.spv"));
                let bytes: Vec<_> = p.fragment.iter().flat_map(|v| v.to_le_bytes()).collect();
                relift_cache::write_if_changed(&path, &bytes).unwrap();
            }
        }
    }
}

#[test]
fn subword_operands_and_waits() {
    for wide in [false, true] {
        let mut words = program(3);
        words[10] = 0xbf8c_0001;
        let e = compile(&words, wide).unwrap_err();
        assert!(e.contains("VM completion"), "{e}");
        let mut words = program(3);
        words[3] = 0x0600_0404;
        let e = compile(&words, wide).unwrap_err();
        assert!(e.contains("VM completion"), "{e}");
        let mut words = program(3);
        words[1] = 0xbf80_0000;
        let e = compile(&words, wide).unwrap_err();
        assert!(e.contains("undefined or wave-dependent operand"), "{e}");
    }
}
