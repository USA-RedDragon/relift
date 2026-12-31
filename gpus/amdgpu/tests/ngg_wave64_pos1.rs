use relift_gpu_amdgpu::lower::{
    NggClipExports, NggClipWitness, NggExportRead as Read, ngg_wave64_clip_exports,
    ngg_wave64_exports,
};

const CODE: [u32; 14] = [
    0x887c1110, 0xbf900009, 0xbefe040c, 0xf8000941, 7, 0xbefe040e, 0xf80000cf, 0x03020100,
    0xf80008df, 0x0b0a0908, 0xf8000203, 0x00000d0c, 0xbf800000, 0xbf810000,
];
const PATH: &[usize] = &[0, 1, 2, 3, 4, 5, 6, 7, 8, 9];
const LINK: &[(u8, u8)] = &[(32, 3)];

fn clip(mask: u8) -> NggClipWitness {
    NggClipWitness {
        clip_mask: mask,
        position_format: 0x44,
        output_control: 0x00400000 | u32::from(mask),
    }
}

fn ready(_: usize, at: usize, read: Read) -> Option<u64> {
    Some(match read {
        Read::Scalar(16) => 3,
        Read::Scalar(17) => 1 << 12,
        Read::M0 => 0x1003,
        Read::Exec if at == 3 => 1,
        Read::Exec => 7,
        Read::Vector(7, 0) => 0x200400,
        Read::Vector(r, l) => 0x80000000 | u64::from(l) << 8 | u64::from(r),
        _ => return None,
    })
}

fn check(code: &[u32], witness: NggClipWitness) -> Result<NggClipExports, &'static str> {
    ngg_wave64_clip_exports(code, 1, &[PATH], LINK, witness, ready)
}

#[test]
fn exact_clip_records() {
    for mask in [1, 15] {
        let mut code = CODE;
        code[8] = 0xf80008d0 | u32::from(mask);
        let out = ngg_wave64_clip_exports(&code, 1, &[PATH], LINK, clip(mask), |w, at, r| {
            if mask == 1 && matches!(r, Read::Vector(9..=11, _)) {
                panic!("disabled component read");
            }
            ready(w, at, r)
        })
        .unwrap();
        assert_eq!(out.exports.primitives, [Some([0, 1, 2])]);
        assert_eq!(out.distances.len(), 3);
        for lane in 0..3 {
            let x = 0x80000000 | (lane as u32) << 8;
            assert_eq!(out.exports.positions[lane], [x, x + 1, x + 2, x + 3]);
            assert_eq!(
                out.distances[lane],
                if mask == 1 {
                    [Some(x + 8), None, None, None]
                } else {
                    [Some(x + 8), Some(x + 9), Some(x + 10), Some(x + 11)]
                }
            );
            assert_eq!(
                out.exports.parameters[0][lane],
                [Some(x + 12), Some(x + 13), None, None]
            );
        }
        assert_eq!(
            ngg_wave64_exports(&code, 1, &[PATH], LINK, ready).err(),
            Some("NGG export layout")
        );
    }
}

#[test]
fn reject_pos1_without_done() {
    let mut code = CODE;
    code[8] = 0xf80000df;
    assert_eq!(
        check(&code, clip(15)).err(),
        Some("NGG export layout"),
        "POS1 must set DONE"
    );
}

#[test]
fn reject_position_layout_misses() {
    for (index, word) in [(6, 0xf80008cf), (8, 0xf80008d7), (8, 0xf80008ef)] {
        let mut code = CODE;
        code[index] = word;
        assert_eq!(check(&code, clip(15)).err(), Some("NGG export layout"));
    }
    let mut code = CODE;
    code.swap(6, 8);
    assert_eq!(check(&code, clip(15)).err(), Some("NGG export layout"));
}

#[test]
fn reject_unproved_components() {
    for (control, reason) in [
        (0, "NGG POS1 clip control"),
        (0x01210000, "NGG POS1 misc"),
        (0x00400f0f, "NGG POS1 cull"),
        (0x00400001, "NGG POS1 clip control"),
    ] {
        let mut witness = clip(15);
        witness.output_control = control;
        assert_eq!(check(&CODE, witness).err(), Some(reason));
    }
    let mut witness = clip(15);
    witness.position_format = 4;
    assert_eq!(check(&CODE, witness).err(), Some("NGG POS1 format"));
    assert_eq!(check(&CODE, clip(7)).err(), Some("NGG POS1 clip mask"));
    for (r, value, reason) in [
        (Read::Vector(10, 2), None, "NGG export source"),
        (Read::Exec, Some(15), "NGG export lanes"),
    ] {
        let result = ngg_wave64_clip_exports(&CODE, 1, &[PATH], LINK, clip(15), |w, at, reg| {
            if at == 6 && reg == r {
                value
            } else {
                ready(w, at, reg)
            }
        });
        assert_eq!(result.err(), Some(reason));
    }
}

#[test]
fn reject_bypassed_pos1() {
    let mut code = CODE.to_vec();
    code.insert(8, 0xbf850002);
    let path = &[0, 1, 2, 3, 4, 5, 6, 8, 9, 10][..];
    let result = ngg_wave64_clip_exports(&code, 1, &[path], LINK, clip(15), |w, at, reg| {
        if reg == Read::Scc {
            Some(1)
        } else {
            ready(w, at, reg)
        }
    });
    assert_eq!(result.err(), Some("NGG POS1 incomplete"));
}
