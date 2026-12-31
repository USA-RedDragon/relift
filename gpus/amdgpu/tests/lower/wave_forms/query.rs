use super::super::common::mimg;
use super::{
    EXEC_LO, KEEP, MASK, check, global, int, options, prog, refuse, sop1, sopp, store, vop1, vop2,
};
use relift_gpu_amdgpu::lower::{Lower, fault};
use relift_gpu_amdgpu::{Decode, Isa};

fn query(dim: u32, mask: u32) -> Vec<u32> {
    mimg(14, dim, mask, false, [2, 2, 2, 0])
}

fn view(dim: u32) -> [u32; 8] {
    let height = if dim == 0 { 0 } else { 4 };
    let layers = if dim == 5 { 0x0002_0006 } else { 0 };
    [
        0xffff_ffff,
        0x8000_0000 | 77 << 20 | 255,
        0x8000_000a | height << 14,
        (8 + dim) << 28 | 0x0004_1fac,
        layers,
        4 << 4,
        0,
        0,
    ]
}

fn run(
    label: &str,
    dim: u32,
    mask: u32,
    desc: [u32; 8],
    levels: [u32; 4],
    results: Option<&[[u32; 4]]>,
) {
    let mut code = vec![
        vop2(26, 1, int(2), 0),
        global(12, 2, 1, 0, 0, 0),
        vop1(1, 3, 4),
        vop1(1, 4, 4),
        vop1(1, 5, 4),
        sopp(12, 0),
        sop1(4, EXEC_LO, 2),
        query(dim, mask),
        sopp(12, 0),
        sop1(4, EXEC_LO, int(-1)),
    ];
    let mut input = vec![0x5555_5555; 320];
    for (lane, value) in input[..64].iter_mut().enumerate() {
        *value = if MASK >> lane & 1 == 0 {
            u32::MAX
        } else {
            levels[(lane / 2) % 4]
        };
    }
    let mut expected = input.clone();
    for reg in 0..4 {
        let start = 64 * (reg + 1);
        code.push(store(2 + reg as u32, start));
        for lane in 0..64 {
            let prior = if reg == 0 { input[lane] } else { KEEP };
            expected[start + lane] = match results.and_then(|rows| rows.get(reg)) {
                Some(row) if MASK >> lane & 1 != 0 => row[(lane / 2) % 4],
                _ => prior,
            };
        }
    }
    let fault = if results.is_some() { 0 } else { fault::IMAGE };
    check(label, &code, &desc, &input, &expected, fault);
}

#[test]
fn query_exec() {
    let levels = [0, 1, 2, 3];
    let width = [21, 10, 5, 2];
    let height = [2, 1, 1, 1];
    run("width", 0, 1, view(0), levels, Some(&[width]));
    run(
        "plane",
        1,
        11,
        view(1),
        levels,
        Some(&[width, height, [4; 4]]),
    );
    run(
        "array",
        5,
        15,
        view(5),
        levels,
        Some(&[width, height, [5; 4], [4; 4]]),
    );
    run("sparse", 5, 5, view(5), levels, Some(&[width, [5; 4]]));
    run("null", 5, 15, [0; 8], [u32::MAX; 4], Some(&[[0; 4]; 4]));
}

#[test]
fn query_faults() {
    let levels = [0, 1, 2, 3];
    run("mip", 0, 1, view(0), [0, 1, 2, 4], None);
    run("type", 0, 1, view(1), levels, None);
    let mut bad = view(5);
    bad[4] = 0x0007_0006;
    run("layers", 5, 15, bad, levels, None);
    let mut bad = view(0);
    bad[3] |= 5 << 12;
    run("reversed", 0, 1, bad, levels, None);
    let mut bad = view(0);
    bad[5] = 3 << 4;
    run("extent", 0, 1, bad, levels, None);
    let mut bad = view(0);
    bad[2] |= 0x1000;
    run("reserved", 0, 1, bad, levels, None);
    let mut bad = [0; 8];
    bad[7] = 1;
    run("notnull", 0, 1, bad, levels, None);
}

#[test]
fn query_guards() {
    let p = Isa::Ps5.decode_all(&prog(&[query(0, 1)])).unwrap();
    assert!(Isa::Ps5.lower(&p, &options()).is_err());
    for dim in [2, 3, 4, 6, 7] {
        refuse(query(dim, 1), "RESINFO dimension");
    }
    for (dim, mask) in [(0, 0), (0, 2), (1, 4)] {
        refuse(query(dim, mask), "RESINFO components");
    }
    refuse(
        mimg(14, 1, 3, false, [2, 255, 2, 0]),
        "RESINFO register span",
    );
    refuse(
        mimg(14, 1, 3, false, [2, 2, 25, 0]),
        "RESINFO register span",
    );
    for bit in [30, 31] {
        let mut op = query(0, 1);
        op[1] |= 1 << bit;
        refuse(op, "RESINFO controls");
    }
    refuse(mimg(14, 0, 1, true, [2, 2, 2, 0]), "RESINFO controls");
}
