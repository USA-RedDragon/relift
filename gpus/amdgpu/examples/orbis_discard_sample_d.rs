use relift_gpu_amdgpu::lower::{Options, Stage, lower_pixel_discard};
use relift_gpu_amdgpu::{Decode, Isa};

fn main() {
    for (name, sample) in [
        ("DiscardGrad", &[0xf0880f08, 0x00400802][..]),
        (
            "DiscardGradArray",
            &[0xf0880f2c, 0x00400802, 0x06050403, 0x0907][..],
        ),
    ] {
        let mut words = Vec::new();
        for (r, value) in [0.0f32, 0.5, 0.125, 0.0, 0.25, 0.75, 0.0, 1.0]
            .into_iter()
            .enumerate()
        {
            words.extend([0x7e0002ff | ((r as u32 + 2) << 17), value.to_bits()]);
        }
        let skip = u32::try_from(sample.len() + 4).unwrap();
        words.extend([0x7c2200ff, 0x41880000, 0xbf880000 | skip]);
        words.extend_from_slice(sample);
        words.extend([
            0xbf8c3f70, 0xf800180f, 0x0b0a0908, 0xbf810000, 0xf8001890, 0, 0xbf810000,
        ]);
        let p = Isa::Ps5
            .decode_all(&words)
            .expect("decode discard IMAGE_SAMPLE_D");
        let mut o = Options::graphics(Stage::Pixel, 12, 1 << 8);
        o.wave64 = true;
        o.color_format = 9;
        o.float_mode = 0xc0;
        o.ieee = false;
        o.combined_sampler = true;
        o.dx10_clamp = Some(false);
        let spv = lower_pixel_discard(&p, &o).expect("lower discard IMAGE_SAMPLE_D");
        emit(&format!("{name}Code"), &words);
        emit(name, &spv);
    }
}

fn emit(name: &str, spv: &[u32]) {
    println!("static const uint32_t {name}[] = {{");
    for row in spv.chunks(8) {
        let row: Vec<_> = row.iter().map(|word| format!("0x{word:08x},")).collect();
        println!("    {}", row.join(" "));
    }
    println!("}};");
}
