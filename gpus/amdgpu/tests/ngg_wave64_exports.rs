use relift_gpu_amdgpu::lower::{NggExportRead as Read, NggExports, ngg_wave64_exports};

const CODE: &[u32] = &[
    0xbf850002, 0x887c1110, 0xbf900009, 0xbefe040c, 0xbf880002, 0xf8000941, 7, 0xbefe040e,
    0xbf880006, 0xf80008cf, 0x03020100, 0xf800020f, 0x0b0a0908, 0xf8000213, 0x00000d0c, 0xbf810000,
];
const FULL: &[usize] = &[0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11];
const ZERO: &[usize] = &[0, 1, 2, 3, 4, 6, 7, 11];
const LINK: &[(u8, u8)] = &[(32, 15), (33, 3)];

fn group(
    v: u32,
    p: u32,
    paths: &[&[usize]],
    edit: impl Fn(usize, usize, Read, u64) -> Option<u64>,
) -> Result<NggExports, &'static str> {
    ngg_wave64_exports(CODE, paths.len(), paths, LINK, |wave, at, read| {
        let value = match read {
            Read::Scc => u64::from(wave != 0),
            Read::Scalar(16) => u64::from(v),
            Read::Scalar(17) => u64::from(p << 12),
            Read::M0 => u64::from(v | (p << 12)),
            Read::RequestVisible => 1,
            Read::Exec => {
                let count = if at <= 5 { p } else { v };
                let len = count.saturating_sub(wave as u32 * 64).min(64);
                u64::MAX.checked_shr(64 - len).unwrap_or(0)
            }
            Read::Vector(7, lane) => (2 << 20) | (1 << 10) | u64::from(lane),
            Read::Vector(r, lane) => (wave as u64) << 24 | u64::from(lane) << 8 | u64::from(r),
            _ => return None,
        };
        edit(wave, at, read, value)
    })
}

#[test]
fn reject_index_at_count() {
    let result = group(3, 1, &[FULL], |_, _, r, x| {
        Some(if r == Read::Vector(7, 0) { 3 << 20 } else { x })
    });
    assert_eq!(
        result.err(),
        Some("NGG export index"),
        "FAST index equals V"
    );
}

#[test]
fn link_and_lane_misses() {
    let mut duplicate = CODE.to_vec();
    duplicate[13] = 0xf8000203;
    for (code, link) in [
        (&duplicate[..], LINK),
        (CODE, &LINK[..1]),
        (CODE, &[(32, 15), (33, 3), (34, 1)][..]),
    ] {
        assert_eq!(
            ngg_wave64_exports(code, 1, &[FULL], link, |_, _, _| None).err(),
            Some("NGG export layout")
        );
    }
    assert_eq!(
        group(3, 1, &[FULL], |_, at, r, x| Some(
            if at == 9 && r == Read::Exec { 15 } else { x }
        ))
        .err(),
        Some("NGG export lanes")
    );
}

#[test]
fn exact_full_group() {
    let out = group(
        128,
        128,
        &[FULL, &[0, 3, 4, 5, 6, 7, 8, 9, 10, 11]],
        |_, _, _, x| Some(x),
    )
    .unwrap();
    assert_eq!(out.positions.len(), 128);
    assert_eq!(
        out.positions[64],
        [0x1000000, 0x1000001, 0x1000002, 0x1000003]
    );
    assert_eq!(
        out.parameters[0][63],
        [Some(0x3f08), Some(0x3f09), Some(0x3f0a), Some(0x3f0b)]
    );
    assert_eq!(
        out.parameters[1][127],
        [Some(0x1003f0c), Some(0x1003f0d), None, None]
    );
    assert_eq!(out.primitives[127], Some([63, 1, 2]), "FAST third index");
}

#[test]
fn zero_null_and_degenerate_are_distinct() {
    let zero = group(0, 0, &[ZERO], |_, _, _, x| Some(x)).unwrap();
    assert!(zero.positions.is_empty() && zero.primitives.is_empty());
    assert_eq!(zero.parameters.len(), 2);
    assert!(zero.parameters.iter().all(Vec::is_empty));
    let null = group(3, 1, &[FULL], |_, _, read, x| {
        Some(if read == Read::Vector(7, 0) {
            1 << 31
        } else {
            x
        })
    })
    .unwrap();
    assert_eq!(null.primitives, [None]);
    assert_eq!(
        null.positions,
        [[0, 1, 2, 3], [256, 257, 258, 259], [512, 513, 514, 515]]
    );
    assert_eq!(null.parameters[1][2], [Some(524), Some(525), None, None]);
    let code = [
        0x887c1110, 0xbf900009, 0xf8000941, 7, 0xf80008cf, 0x03020100, 0xbf810000,
    ];
    let dummy = ngg_wave64_exports(
        &code,
        1,
        &[&[0, 1, 2, 3, 4]],
        &[],
        |_, _, read| match read {
            Read::Scalar(16) | Read::Exec => Some(1),
            Read::Scalar(17) => Some(1 << 12),
            Read::M0 => Some(0x1001),
            Read::Vector(7, 0) => Some(0),
            Read::Vector(0..=3, 0) => Some(u64::from(u32::MAX)),
            _ => None,
        },
    )
    .unwrap();
    assert_eq!(dummy.primitives, [Some([0; 3])]);
    assert_eq!(dummy.positions, [[u32::MAX; 4]]);
    assert!(dummy.parameters.is_empty());
    assert!(dummy.is_culled_pattern());
    assert!(!null.is_culled_pattern());
}

#[test]
fn reject_incomplete_or_inconsistent_witnesses() {
    for (v, p) in [(0, 1), (1, 0), (129, 1), (1, 129), (2048, 1)] {
        assert_eq!(
            group(v, p, &[FULL], |_, _, _, x| Some(x)).unwrap_err(),
            "NGG export counts"
        );
    }
    for (read, bad, why) in [
        (Read::Vector(7, 0), Some(4 << 20), "NGG export index"),
        (Read::Vector(7, 0), Some(1 << 30), "NGG export flags"),
        (Read::Vector(13, 2), None, "NGG export source"),
        (Read::M0, Some(0x1002), "NGG export M0"),
        (Read::Scc, Some(1), "NGG export edge"),
    ] {
        assert_eq!(
            group(3, 1, &[FULL], |_, _, r, x| if r == read {
                bad
            } else {
                Some(x)
            })
            .unwrap_err(),
            why
        );
    }
    assert_eq!(
        group(3, 1, &[FULL], |_, at, _, x| if at == 10 {
            Some(3)
        } else {
            Some(x)
        })
        .unwrap_err(),
        "NGG export lanes"
    );
    assert_eq!(
        group(3, 1, &[&[0, 1, 2, 3, 4, 5, 6, 7, 11]], |_, at, r, x| Some(
            if at == 7 && r == Read::Exec { 0 } else { x }
        ))
        .err(),
        Some("NGG export incomplete")
    );
    assert_eq!(
        group(3, 1, &[ZERO], |_, _, _, x| Some(x)).unwrap_err(),
        "NGG export edge"
    );
    assert_eq!(
        group(3, 1, &[&FULL[..8]], |_, _, _, x| Some(x)).unwrap_err(),
        "NGG export path"
    );
    assert_eq!(
        group(3, 1, &[FULL, FULL], |_, _, r, x| Some(if r == Read::Scc {
            0
        } else {
            x
        }))
        .unwrap_err(),
        "NGG export sender"
    );
    assert_eq!(
        group(
            65,
            1,
            &[FULL, &[0, 3, 4, 6, 7, 8, 9, 10, 11]],
            |_, _, r, x| (r != Read::RequestVisible).then_some(x)
        )
        .unwrap_err(),
        "NGG export order"
    );
}
