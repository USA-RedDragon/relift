use relift_gpu_amdgpu::lower::{Lower, Options, Stage};
use relift_gpu_amdgpu::{Decode, Isa};

const QUERY: &[u32] = &[
    0xbe8c047e, 0xbefe0a7e, 0x100400ff, 0x3e000000, 0x7e060280, 0xbefe040c, 0x7e0802f2, 0x7c2200ff,
    0x41840000, 0xbf880006, 0xf1800308, 0x00400802, 0xbf8c3f70, 0xf800180f, 0x04030908, 0xbf810000,
    0xf8001890, 0, 0xbf810000,
];

const SNAPSHOT: &[u32] = &[
    0xf40c0400, 0xfa000000, 0xf4080600, 0xfa000020, 0xbf8cc07f, 0xbe8c047e, 0xbefe0a7e, 0x100400ff,
    0x3e000000, 0x7e0602f0, 0xbefe040c, 0x7e0802f2, 0xf1800308, 0x00c40802, 0xbf8c3f70, 0x7c2200ff,
    0x41840000, 0xbf880003, 0xf800180f, 0x04030908, 0xbf810000, 0xf8001890, 0, 0xbf810000,
];

const VCCZ: &[u32] = &[
    0xf40c0400, 0xfa000000, 0xf4080600, 0xfa000020, 0xbf8cc07f, 0xbe8c047e, 0xbefe0a7e, 0x100400ff,
    0x3e000000, 0x7e0602f0, 0x7e100280, 0x7e120280, 0x7e080202, 0x7c0808f0, 0xbf860003, 0xf1800308,
    0x00c40802, 0xbf8c3f70, 0xbefe040c, 0x7e0802f2, 0x7c2200ff, 0x41840000, 0xbf880003, 0xf800180f,
    0x04030908, 0xbf810000, 0xf8001890, 0, 0xbf810000,
];

fn emit(name: &str, words: &[u32]) {
    println!("static const uint32_t {name}[] = {{");
    for row in words.chunks(8) {
        let row: Vec<_> = row.iter().map(|word| format!("0x{word:08x},")).collect();
        println!("    {}", row.join(" "));
    }
    println!("}};");
}

fn main() {
    let (words, users) = match std::env::args().nth(1).as_deref() {
        Some("snapshot") => (SNAPSHOT, 2),
        Some("vccz") => (VCCZ, 3),
        _ => (QUERY, 12),
    };
    let program = Isa::Ps5
        .decode_all(words)
        .expect("decode discard LOD query");
    let mut options = Options::graphics(Stage::Pixel, users, 1 << 8);
    options.wave64 = true;
    options.color_format = 9;
    options.float_mode = 0xc0;
    options.ieee = false;
    options.combined_sampler = true;
    if users != 12 {
        options.dx10_clamp = Some(false);
        let spv = relift_gpu_amdgpu::lower::lower_pixel_discard_snapshot(&program, &options)
            .expect("lower discard snapshot LOD query");
        emit("DiscardLodSnapshotCode", words);
        emit("DiscardLodSnapshot", &spv);
        return;
    }
    let spv = Isa::Ps5
        .lower(&program, &options)
        .expect("lower discard LOD query");
    emit("DiscardLodCode", QUERY);
    emit("DiscardLod", &spv);
}
