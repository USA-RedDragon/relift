use relift_gpu_amdgpu::lower::{Lower, Options, Stage};
use relift_gpu_amdgpu::{Decode, Isa};

#[derive(Clone, Copy, PartialEq, Eq)]
enum Case {
    Before,
    After,
    Branch,
    All,
    Depth,
}

fn pixel(case: Case) -> Vec<u32> {
    let sampled = matches!(case, Case::Before | Case::After);
    let mut program = vec![0x7e2002f2, 0x7e220280, 0x7e2402ff, 0x3e800000];
    let sample = [0xf0800f09, 0x00400802, 0xbf8c3f70];
    if sampled {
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

fn main() {
    for (name, case) in [
        ("DiscardBefore", Case::Before),
        ("DiscardAfter", Case::After),
        ("DiscardBranch", Case::Branch),
        ("DiscardAll", Case::All),
        ("DiscardDepth", Case::Depth),
    ] {
        println!("static const uint32_t {name}[] = {{");
        for row in pixel(case).chunks(8) {
            let row: Vec<_> = row.iter().map(|word| format!("0x{word:08x},")).collect();
            println!("    {}", row.join(" "));
        }
        println!("}};");
    }
}
