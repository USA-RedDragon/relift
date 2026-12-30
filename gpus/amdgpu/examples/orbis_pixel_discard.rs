use relift_gpu_amdgpu::lower::{Lower, Options, Stage};
use relift_gpu_amdgpu::{Decode, Isa};

#[derive(Clone, Copy, PartialEq, Eq)]
enum Case {
    Before,
    After,
    LevelZero,
    Branch,
    All,
    Depth,
}

fn pixel(case: Case) -> Vec<u32> {
    let sampled = matches!(case, Case::Before | Case::After | Case::LevelZero);
    let mut program = vec![0x7e2002f2, 0x7e220280, 0x7e2402ff, 0x3e800000];
    let sample = [0xf0800f09, 0x00400802, 0xbf8c3f70];
    if case == Case::LevelZero {
        program.push(0x7e0602f0);
    } else if sampled {
        program.extend([0x100400ff, 0x3d000000, 0x7e0602f0]);
    }
    if case == Case::After {
        program.extend(sample);
    }
    if case == Case::Branch {
        program.extend([0xbf00800c, 0xbf840002]);
    }
    match case {
        Case::All => program.push(0x7c200080),
        Case::After => program.push(0x7c2216f0),
        _ => program.extend([0x7c2200ff, 0x41800000]),
    }
    let branch = program.len();
    program.push(0xbf880000);
    if case == Case::Before {
        program.extend(sample);
    }
    if case == Case::LevelZero {
        program.extend([0x100400ff, 0x3e800000, 0xf09c0f08, 0x00400802, 0xbf8c3f70]);
    }
    if case == Case::Depth {
        program.extend([0xf8000081, 18]);
    }
    program.extend([
        0xf800180f,
        if sampled { 0x0b0a0908 } else { 0x10111110 },
        0xbf810000,
    ]);
    let skip = u32::try_from(program.len() - branch - 1).unwrap();
    program[branch] |= skip;
    program.extend([0xf8001890, 0, 0xbf810000]);
    let p = Isa::Ps5.decode_all(&program).expect("decode alpha test");
    let mut o = Options::graphics(Stage::Pixel, 13, 1 << 8);
    o.wave64 = true;
    o.color_format = 9;
    o.float_mode = 0xc0;
    o.ieee = false;
    o.combined_sampler = sampled;
    Isa::Ps5.lower(&p, &o).expect("lower alpha test")
}

const DISCARD_LOAD: &[u32] = &[
    0x7e040208, 0x7e0a0281, 0x7e000209, 0x7c2200f0, 0xbf880007, 0xf0000d0a, 0x802, 5, 0xbf8c3f70,
    0xf800180f, 0x0a090908, 0xbf810000, 0xf8001890, 0, 0xbf810000,
];

fn load_pixel() -> Vec<u32> {
    let p = Isa::Ps5
        .decode_all(DISCARD_LOAD)
        .expect("decode discard IMAGE_LOAD");
    let mut o = Options::graphics(Stage::Pixel, 10, 0);
    o.wave64 = true;
    o.color_format = 9;
    o.float_mode = 0xc0;
    o.ieee = false;
    Isa::Ps5.lower(&p, &o).expect("lower discard IMAGE_LOAD")
}

const DISCARD_COMPARE: &[u32] = &[
    0x7e0602ff, 0x3f000000, 0x7e0a02ff, 0x3e800000, 0x7c2200ff, 0x41880000, 0xbf880008, 0x100800ff,
    0x3d000000, 0xf0bc0108, 0x00400803, 0xbf8c3f70, 0xf800180f, 0x03080808, 0xbf810000, 0xf8001890,
    0, 0xbf810000,
];

fn compare_pixel() -> Vec<u32> {
    let p = Isa::Ps5
        .decode_all(DISCARD_COMPARE)
        .expect("decode discard IMAGE_SAMPLE_C_LZ");
    let mut o = Options::graphics(Stage::Pixel, 12, 1 << 8);
    o.wave64 = true;
    o.color_format = 9;
    o.float_mode = 0xc0;
    o.ieee = false;
    o.combined_sampler = true;
    Isa::Ps5
        .lower(&p, &o)
        .expect("lower discard IMAGE_SAMPLE_C_LZ")
}

const DISCARD_SNAPSHOT_COMPARE: &[u32] = &[
    0xf40c0200, 0xfa000000, 0xf40c0400, 0xfa000020, 0xf4080600, 0xfa000040, 0xbf8cc07f, 0x7e000280,
    0x7e020281, 0xf0000908, 0x00020800, 0xbf8c3f70, 0x7e0602ff, 0x3f000000, 0x7e0802ff, 0x3e800000,
    0x7e0a02ff, 0x3e800000, 0xf0bc0108, 0x00c40603, 0xbf8c3f70, 0x7c2212f0, 0xbf880003, 0xf800180f,
    0x09060608, 0xbf810000, 0xf8001890, 0, 0xbf810000,
];

const DISCARD_SNAPSHOT: &[u32] = &[
    0xf40c0400, 0xfa000000, 0xf4040200, 0xfa000020, 0xbf8cc07f, 0x7e040208, 0x7e0a0281, 0x7e000209,
    0xf0000d0a, 0x00040802, 5, 0xbf8c3f70, 0x7c2200f0, 0xbf880003, 0xf800180f, 0x0a090908,
    0xbf810000, 0xf8001890, 0, 0xbf810000,
];

fn snapshot_pixel(words: &[u32]) -> Vec<u32> {
    let p = Isa::Ps5.decode_all(words).expect("decode discard snapshot");
    let mut o = Options::graphics(Stage::Pixel, 2, 0);
    o.wave64 = true;
    o.color_format = 9;
    o.float_mode = 0xc0;
    o.ieee = false;
    o.combined_sampler = true;
    o.dx10_clamp = Some(false);
    relift_gpu_amdgpu::lower::lower_pixel_discard_snapshot(&p, &o).expect("lower discard snapshot")
}

const DISCARD_MRT: &[u32] = &[
    0x7e080200, 0x7e0002ff, 0x38003c00, 0x7e0202ff, 0x3c003400, 0x7e0402ff, 0x3e800000, 0x7c2208f0,
    0xbf880005, 0xf800140f, 0x0100, 0xf8000811, 2, 0xbf810000, 0xf8001890, 0, 0xbf810000,
];

const DISCARD_SNAPSHOT_MRT: &[u32] = &[
    0xf4000100, 0xfa000000, 0xbf8cc07f, 0x7e080204, 0x7e0002ff, 0x38003c00, 0x7e0202ff, 0x3c003400,
    0x7e0402ff, 0x3e800000, 0x7c2208f0, 0xbf880005, 0xf800140f, 0x0100, 0xf8000811, 2, 0xbf810000,
    0xf8001890, 0, 0xbf810000,
];

fn snapshot_mrt_pixel() -> Vec<u32> {
    let p = Isa::Ps5
        .decode_all(DISCARD_SNAPSHOT_MRT)
        .expect("decode discard snapshot MRT");
    let mut o = Options::graphics(Stage::Pixel, 2, 0);
    o.wave64 = true;
    o.color_format = 0x14;
    o.float_mode = 0xc0;
    o.ieee = false;
    o.dx10_clamp = Some(false);
    relift_gpu_amdgpu::lower::lower_pixel_discard_snapshot(&p, &o)
        .expect("lower discard snapshot MRT")
}

fn mrt_pixel() -> Vec<u32> {
    let p = Isa::Ps5
        .decode_all(DISCARD_MRT)
        .expect("decode discard MRT");
    let mut o = Options::graphics(Stage::Pixel, 1, 0);
    o.wave64 = true;
    o.color_format = 0x14;
    o.float_mode = 0xc0;
    o.ieee = false;
    relift_gpu_amdgpu::lower::lower_pixel_discard(&p, &o).expect("lower discard MRT")
}

fn pixel_lz_operands(sample: &[u32], export: u32) -> Vec<u32> {
    let mut words = vec![
        0x7e0402ff, 0x3e000000, 0x7e0602ff, 0x3f200000, 0x7e0802f2, 0x7e120280, 0x7e140280,
        0x7e1602f2, 0x7c2200ff, 0x41800000,
    ];
    let skip = u32::try_from(sample.len() + 4).unwrap();
    words.push(0xbf880000 | skip);
    words.extend_from_slice(sample);
    words.extend([
        0xbf8c3f70, 0xf800180f, export, 0xbf810000, 0xf8001890, 0, 0xbf810000,
    ]);
    let p = Isa::Ps5
        .decode_all(&words)
        .expect("decode authored level-zero sample");
    let mut o = Options::graphics(Stage::Pixel, 12, 1 << 8);
    o.wave64 = true;
    o.color_format = 9;
    o.float_mode = 0xc0;
    o.ieee = false;
    o.combined_sampler = true;
    Isa::Ps5
        .lower(&p, &o)
        .expect("lower authored level-zero sample operands")
}

const DISCARD_GUARDED: &[u32] = &[
    0x7e0802f2, 0xbf068102, 0xbf840007, 0xf4000100, 0xfa000000, 0xf4000140, 0xfa000004, 0xbf8cc07f,
    0x36080804, 0x36080805, 0x7c2208f0, 0xbf880003, 0xf800180f, 0x04040404, 0xbf810000, 0xf8001890,
    0, 0xbf810000,
];

const DISCARD_FORWARD: &[u32] = &[
    0x7e0802f2, 0xbf078102, 0xbe8203f2, 0xbf850009, 0xf4000080, 0xfa000000, 0xbf8cc07f, 0xbf070280,
    0xbf840004, 0xf4000140, 0xfa000004, 0xbf8cc07f, 0x36080805, 0x36080802, 0x7c2208f0, 0xbf880003,
    0xf800180f, 0x04040404, 0xbf810000, 0xf8001890, 0, 0xbf810000,
];

const DISCARD_NESTED: &[u32] = &[
    0x7e0802f2, 0xbf068102, 0xbf84000a, 0xf4000100, 0xfa000000, 0xbf8cc07f, 0x36080804, 0xbf070480,
    0xbf840004, 0xf4000140, 0xfa000004, 0xbf8cc07f, 0x36080805, 0x7c2208f0, 0xbf880003, 0xf800180f,
    0x04040404, 0xbf810000, 0xf8001890, 0, 0xbf810000,
];

const DISCARD_SURVIVORS: &[u32] = &[
    0xbe90047e, 0xbefe0a7e, 0x7e080202, 0x7c0808f0, 0x8a926a10, 0xbf840008, 0xbefe0412, 0xf4000100,
    0xfa000000, 0xbf8cc07f, 0x7e080204, 0xf800180f, 0x04040404, 0xbf810000, 0xf8001890, 0,
    0xbf810000,
];

fn guarded_pixel(words: &[u32]) -> Vec<u32> {
    let p = Isa::Ps5.decode_all(words).expect("decode guarded pixel");
    let mut o = Options::graphics(Stage::Pixel, 3, 0);
    o.wave64 = true;
    o.color_format = 9;
    o.float_mode = 0xc0;
    o.ieee = false;
    o.dx10_clamp = Some(false);
    relift_gpu_amdgpu::lower::lower_pixel_discard_snapshot(&p, &o).expect("lower guarded pixel")
}

fn emit(name: &str, spv: &[u32]) {
    println!("static const uint32_t {name}[] = {{");
    for row in spv.chunks(8) {
        let row: Vec<_> = row.iter().map(|word| format!("0x{word:08x},")).collect();
        println!("    {}", row.join(" "));
    }
    println!("}};");
}

fn snapshot_color() {
    for (name, format, exp) in [
        ("Packed", 4, 0xf8001c0f),
        ("Pair", 4, 0xf8001c03),
        ("Red", 1, 0xf8001801),
    ] {
        let mut words = vec![
            0xbefc0302, 0xf4000100, 0xfa000000, 0xbf8cc07f, 0xc8200000, 0xc8210001, 0x7e0e0204,
            0x7e1202ff, 0x38003400, 0x7c2204ff, 0x41880000, 0xbf880003, exp, 0xffff0907,
            0xbf810000, 0xf8001890, 0, 0xbf810000,
        ];
        let mut o = Options::graphics(Stage::Pixel, 2, 0x2b02);
        o.wave64 = true;
        o.float_mode = 0xc0;
        o.ieee = false;
        o.color_format = format;
        o.dx10_clamp = Some(false);
        let lower = |code: &[u32]| {
            let p = Isa::Ps5.decode_all(code).unwrap();
            relift_gpu_amdgpu::lower::lower_pixel_discard_snapshot(&p, &o).unwrap()
        };
        emit(&format!("Discard{name}Code"), &words);
        emit(&format!("Discard{name}"), &lower(&words));
        words.splice(4..6, [0x7e1002f2]);
        emit(&format!("Discard{name}DeadIJ"), &lower(&words));
    }
}

fn main() {
    let arg = std::env::args().nth(1);
    if arg.as_deref() == Some("snapshot-color") {
        return snapshot_color();
    }
    if matches!(arg.as_deref(), Some("snapshot-center" | "snapshot-flat")) {
        let mut words = vec![
            0xbefc0302, 0xf4000100, 0xfa000000, 0xbf8cc07f, 0xc8200000, 0xc8210001, 0xd5480006,
            0x02051105, 0x7e0e0204, 0x7c2204ff, 0x41880000, 0xbf880003, 0xf800180f, 0x07060708,
            0xbf810000, 0xf8001890, 0, 0xbf810000,
        ];
        let mut o = Options::graphics(Stage::Pixel, 2, 0x2b02);
        o.wave64 = true;
        o.float_mode = 0xc0;
        o.ieee = false;
        o.color_format = 9;
        o.dx10_clamp = Some(false);
        let lower = |code: &[u32]| {
            let p = Isa::Ps5.decode_all(code).unwrap();
            relift_gpu_amdgpu::lower::lower_pixel_discard_snapshot(&p, &o).unwrap()
        };
        if arg.as_deref() == Some("snapshot-flat") {
            words.splice(4..6, [0xc8240400, 0xc8220002, 0xc8250401]);
            emit("DiscardMixedCode", &words);
            emit("DiscardMixed", &lower(&words));
            words.splice(4..7, [0xc8220002]);
            emit("DiscardFlat", &lower(&words));
            return;
        }
        emit("DiscardCenterCode", &words);
        emit("DiscardCenter", &lower(&words));
        words.splice(4..6, [0x7e1002f2]);
        emit("DiscardCenterDeadIJ", &lower(&words));
        return;
    }
    if matches!(arg.as_deref(), Some("snapshot" | "survivor-image")) {
        let mut words = DISCARD_SNAPSHOT.to_vec();
        if arg.as_deref() == Some("survivor-image") {
            words[8..14].rotate_right(2);
            words[9] = 0xbf880007;
        }
        emit("DiscardSnapshotCode", &words);
        emit("DiscardSnapshot", &snapshot_pixel(&words));
        return;
    }
    if arg.as_deref() == Some("snapshot-mrt") {
        emit("DiscardSnapshotMrtCode", DISCARD_SNAPSHOT_MRT);
        emit("DiscardSnapshotMrt", &snapshot_mrt_pixel());
        return;
    }
    if arg.as_deref() == Some("mrt") {
        emit("DiscardMrtCode", DISCARD_MRT);
        emit("DiscardMrt", &mrt_pixel());
        return;
    }
    if arg.as_deref() == Some("array-nsa") {
        emit(
            "DiscardLzArrayNsa",
            &pixel_lz_operands(&[0xf09c072a, 0x00400803, 0x0402], 0x0b0a0908),
        );
        return;
    }
    if arg.as_deref() == Some("volume") {
        emit(
            "DiscardLzVolume",
            &pixel_lz_operands(&[0xf09c0710, 0x00400802], 0x0b0a0908),
        );
        return;
    }
    if arg.as_deref() == Some("nsa") {
        emit(
            "DiscardLzNsa",
            &pixel_lz_operands(&[0xf09c070a, 0x00400803, 2], 0x0b0a0908),
        );
        return;
    }
    if arg.as_deref() == Some("operands") {
        emit(
            "DiscardLzOperands",
            &pixel_lz_operands(&[0xf09c0128, 0x00400802], 0x0b0a0908),
        );
        return;
    }
    if arg.as_deref() == Some("guarded") {
        emit("DiscardGuardedCode", DISCARD_GUARDED);
        emit("DiscardGuarded", &guarded_pixel(DISCARD_GUARDED));
        return;
    }
    if arg.as_deref() == Some("forward") {
        emit("DiscardNestedCode", DISCARD_FORWARD);
        emit("DiscardNested", &guarded_pixel(DISCARD_FORWARD));
        emit("DiscardSurvivorsCode", DISCARD_SURVIVORS);
        emit("DiscardSurvivors", &guarded_pixel(DISCARD_SURVIVORS));
        return;
    }
    if arg.as_deref() == Some("nested") {
        emit("DiscardNestedCode", DISCARD_NESTED);
        emit("DiscardNested", &guarded_pixel(DISCARD_NESTED));
        emit("DiscardSurvivorsCode", DISCARD_SURVIVORS);
        emit("DiscardSurvivors", &guarded_pixel(DISCARD_SURVIVORS));
        return;
    }
    if arg.as_deref() == Some("snapshot-compare") {
        emit("DiscardSnapshotCompareCode", DISCARD_SNAPSHOT_COMPARE);
        emit(
            "DiscardSnapshotCompare",
            &snapshot_pixel(DISCARD_SNAPSHOT_COMPARE),
        );
        return;
    }
    if arg.as_deref() == Some("compare") {
        emit("DiscardCompareCode", DISCARD_COMPARE);
        emit("DiscardCompare", &compare_pixel());
        return;
    }
    if arg.as_deref() == Some("load") {
        emit("DiscardLoadCode", DISCARD_LOAD);
        emit("DiscardLoad", &load_pixel());
        return;
    }
    for (name, case) in [
        ("DiscardBefore", Case::Before),
        ("DiscardAfter", Case::After),
        ("DiscardBranch", Case::Branch),
        ("DiscardAll", Case::All),
        ("DiscardDepth", Case::Depth),
        ("DiscardLevelZero", Case::LevelZero),
    ] {
        emit(name, &pixel(case));
    }
}
