use relift_gpu_amdgpu::lower::{Options, PixelLimits, Stage, lower_pixel_aot};

const LIMITS: PixelLimits = PixelLimits {
    ranges: 0,
    slots: 0,
    fuel: 8,
};

fn launch() -> Options {
    Options {
        color_format: 9,
        float_mode: 0xc0,
        ieee: false,
        dx10_clamp: Some(true),
        ..Options::graphics(Stage::Pixel, 2, 0x302)
    }
}

fn chain(nodes: usize) -> Vec<u32> {
    let mut words = vec![0x0604_04f2; nodes - 2];
    words.extend([0xf800_180f, 0x0302_0302, 0xbf81_0000]);
    words
}

#[test]
fn projected_node_boundary() {
    let options = launch();
    let mut words = chain(4096);
    let p = lower_pixel_aot(&words, &options, 0, LIMITS).unwrap();
    assert_eq!(p.shader_mask, 15);
    words.push(0xbf81_0000);
    let extra = lower_pixel_aot(&words, &options, 0, LIMITS).unwrap();
    assert_eq!(extra.fragment, p.fragment);
    let err = lower_pixel_aot(&chain(4097), &options, 0, LIMITS).unwrap_err();
    assert!(err.to_string().contains("PIX1 static work bound"), "{err}");
}
