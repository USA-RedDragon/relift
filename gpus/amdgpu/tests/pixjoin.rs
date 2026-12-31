use relift_gpu_amdgpu::lower::{Options, PixelAot, PixelLimits, Stage, lower_pixel_aot};

const LIMITS: PixelLimits = PixelLimits {
    ranges: 0,
    slots: 0,
    fuel: 8,
};
const END: u32 = 0xbf81_0000;
const COLOR: u32 = 0xf800_180f;

fn launch() -> Options {
    Options {
        color_format: 9,
        float_mode: 0xc0,
        ieee: false,
        dx10_clamp: Some(true),
        ..Options::graphics(Stage::Pixel, 2, 0x302)
    }
}

fn dump(name: &str, p: &PixelAot) {
    if let Some(dir) = std::env::var_os("PIXJOIN_DIR") {
        let bytes: Vec<_> = p.fragment.iter().flat_map(|x| x.to_le_bytes()).collect();
        std::fs::write(
            std::path::PathBuf::from(dir).join(format!("{name}.spv")),
            bytes,
        )
        .unwrap();
    }
}

#[test]
fn center_color() {
    let words = [0x7e08_02f2, COLOR, 0x0404_0302, END];
    let p = lower_pixel_aot(&words, &launch(), 0, LIMITS).unwrap();
    assert_eq!(p.user_mask, 3);
    assert_eq!(p.shader_mask, 15);
    assert!(!p.barycentric);
    assert_eq!(p.channels, [0; 4]);
    let mut body = &p.fragment[5..];
    let mut bindings = Vec::new();
    let mut atomic = false;
    while !body.is_empty() {
        let (op, next) = body.split_at((body[0] >> 16) as usize);
        match op[0] & 65535 {
            71 if op[2] == 33 => bindings.push(op[3]),
            241 => atomic = true,
            _ => (),
        }
        body = next;
    }
    assert_eq!(bindings, [0, 1, 137], "PIX1 dedicated fault binding");
    assert!(atomic);
    dump("center", &p);
    let mut o = launch();
    o.ps_input_addr |= 0x800;
    let error = lower_pixel_aot(&words[1..], &o, 0, LIMITS).unwrap_err();
    assert!(error.to_string().contains("live position W"));
    for bad in [COLOR ^ 0x800, COLOR ^ 0x1000, COLOR ^ 1, COLOR ^ 16] {
        assert!(lower_pixel_aot(&[bad, 0x0302_0302, END], &o, 0, LIMITS).is_err());
    }
}
#[test]
fn shared_nested_fuel() {
    let words = [
        0xbe86_0384,
        0xbe87_0384,
        0x0604_04f2,
        0x8087_8107,
        0xbf07_8207,
        0xbf85_fffc,
        0x8086_8106,
        0xbf07_8206,
        0xbf85_fff8,
        COLOR,
        0x0203_0302,
        END,
    ];
    for (fuel, name) in [(6, "nested"), (5, "exhausted")] {
        let p = lower_pixel_aot(&words, &launch(), 0, PixelLimits { fuel, ..LIMITS }).unwrap();
        dump(name, &p);
    }
}
#[test]
fn retired_center() {
    let mut o = launch();
    o.wave64 = true;
    let mut words = [
        0xbe9e_047e,
        0xbefe_0a7e,
        0x7c02_04f2,
        0x8a9e_6a1e,
        0xbf84_0004,
        0xbefe_041e,
        COLOR,
        0x0203_0302,
        END,
        0xf800_1890,
        0,
        END,
    ];
    let p = lower_pixel_aot(&words, &o, 0, LIMITS).unwrap();
    dump("retired", &p);
    words[2] = 0xbf80_0000;
    let error = lower_pixel_aot(&words, &o, 0, LIMITS).unwrap_err();
    assert!(error.to_string().contains("PIX1 reduction mask"));
}
const READ: [u32; 2] = [0xf408_0300, 0xfa00_0000];
const WAIT: u32 = 0xbf8c_0000;

#[test]
fn scalar_to_color() {
    let mut words = [READ[0], READ[1], WAIT, 0x7e08_020c, COLOR, 0x0404_0404, END];
    let limits = PixelLimits {
        ranges: 1,
        ..LIMITS
    };
    let p = lower_pixel_aot(&words, &launch(), 0, limits).unwrap();
    assert_eq!(p.sites.len(), 1);
    assert_eq!(p.sites[0].dwords, 4);
    dump("scalar", &p);
    words[2] = 0xbf8c_0170;
    let error = lower_pixel_aot(&words, &launch(), 0, limits).unwrap_err();
    assert!(error.to_string().contains("LGKM completion"));
}
