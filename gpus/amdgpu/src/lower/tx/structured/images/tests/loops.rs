use super::{PREFIX, SAMPLE, TAIL, check};

fn counted(counter: u32, body: &[u32]) -> Vec<u32> {
    let mut words = vec![0xbe80_0385 | counter << 16];
    words.extend(body);
    words.extend([
        0x8080_8100 | counter << 16 | counter,
        0xbf07_8200 | counter,
        0xbf85_0000 | u32::from((-(body.len() as i16 + 3)) as u16),
    ]);
    words
}

fn compile(body: &[u32]) -> Result<usize, String> {
    let words = [&PREFIX[..], body, &TAIL[1..]].concat();
    let module = check(&words, &[[0, 8]]).map_err(|e| e.to_string())?;
    let mut count = 0;
    let mut rest = &module[5..];
    while let Some(&word) = rest.first() {
        count += usize::from(word as u16 == crate::lower::tx::op::LOOP_MERGE);
        rest = &rest[(word >> 16) as usize..];
    }
    Ok(count)
}

#[test]
fn image_wait_paths_and_back_edges() {
    let arms = [
        0xbf06_8000,
        0xbf85_0002,
        0xbf8c_3f70,
        0xbf82_0001,
        0xbf8c_0070,
    ];
    let mut words = [&SAMPLE[..], &arms].concat();
    assert_eq!(compile(&words), Ok(0));
    for index in [4, 6] {
        let saved = std::mem::replace(&mut words[index], 0xbf80_0000);
        assert!(compile(&words).unwrap_err().contains("VM completion"));
        words[index] = saved;
    }
    let mut cycle = counted(6, &[0xbf8c_0000, SAMPLE[0], SAMPLE[1]]);
    cycle.push(0xbf8c_0000);
    assert_eq!(compile(&cycle), Ok(1));
    for index in [1, cycle.len() - 1] {
        let saved = std::mem::replace(&mut cycle[index], 0xbf80_0000);
        assert!(compile(&cycle).unwrap_err().contains("VM completion"));
        cycle[index] = saved;
    }
}

#[test]
fn image_wait_youngest_component() {
    let run = |body: &[u32]| {
        let words = [&PREFIX[..], &SAMPLE, body, &TAIL].concat();
        check(&words, &[[0, 8], [0, 8]]).map_err(|e| e.to_string())
    };
    let mut body = [0xf09c_0f08, 0x8082_0a02, 0xbf8c_3f71, 0x7e18_0307];
    run(&body).expect("old sample ready at vmcnt(1)");
    body[3] = 0x7e18_030b;
    assert!(run(&body).unwrap_err().contains("VM completion"));
    body[3] = 0x7e18_0280;
    run(&body).expect("D16 ends before v12");
    body[3] = 0x7e16_0280;
    assert!(run(&body).unwrap_err().contains("VM completion"));
    body[2] = 0xbf8c_3f70;
    run(&body).expect("post-wait overwrite");
    body[1] = 0x8082_0a06;
    assert!(run(&body).unwrap_err().contains("VM completion"));
    for op in [
        &[0x7e08_02f9, 0x0004_1503][..],
        &[0x3e08_0703],
        &[0x7e14_0307],
    ] {
        let early = [&SAMPLE[..], op, &TAIL[..1]].concat();
        assert!(compile(&early).unwrap_err().contains("VM completion"));
    }
}

#[test]
fn uniform_image_loop_scopes() {
    let sample = [SAMPLE[0], SAMPLE[1], 0xbf8c0000, 0x0604_04f2];
    let inner = counted(6, &sample);
    assert_eq!(compile(&inner), Ok(1));
    assert_eq!(compile(&counted(7, &inner)), Ok(2));
    let second = counted(7, &[0x0608_08f2]);
    assert_eq!(compile(&[inner, second].concat()), Ok(2));
    let early = [&sample[..], &[0xbf06_8000, 0xbf85_0003]].concat();
    assert_eq!(compile(&counted(6, &early)), Ok(1));
    for (opcode, extra) in [(39, 0), (36, 1), (34, 4)] {
        let init: Vec<_> = (4..4 + extra).map(|r| 0x7e00_0280 | r << 17).collect();
        let body = [0xf000_0f08 | opcode << 18, SAMPLE[1], 0xbf8c0000];
        assert_eq!(compile(&[init, counted(6, &body)].concat()), Ok(1));
    }
}

#[test]
fn sampled_lane_retirement_after_exact_restore() {
    let mut body = [
        0xbe86_0385,
        0xbe94_047e,
        0x7c28_0902,
        0xbf88_0004,
        0x0608_08f2,
        0x8086_8106,
        0xbf07_8206,
        0xbf85_fffa,
        0xbefe_0414,
    ];
    let run = |part: &[u32]| {
        let words = [&PREFIX[..], &SAMPLE, &TAIL[..2], part, &TAIL[2..]].concat();
        check(&words, &[[0, 8]]).map_err(|e| e.to_string())
    };
    let module = run(&body).expect("sampled per-lane retirement");
    assert!(module.contains(&0x400f6));
    run(&[
        0xbe86_03c4,
        0xbe94_047e,
        0x7da2_0806,
        0xbf88_0003,
        0x0608_08f2,
        0x8006_8106,
        0xbf82_fffb,
        0xbefe_0414,
    ])
    .expect("bounded EXEC-only termination");
    for (site, word) in [
        (1, 0xbe94_046a),
        (2, 0x7c08_0902),
        (3, 0xbf86_0004),
        (4, 0x7e08_0215),
        (5, 0x8086_8006),
        (8, 0xbefe_0416),
    ] {
        let original = std::mem::replace(&mut body[site], word);
        assert!(run(&body).is_err(), "site {site}");
        body[site] = original;
    }
}

#[test]
fn retirement_loop_explicit_image_versions() {
    let mut body = [
        0xbe86_0385,
        0xbe94_047e,
        0xf09c_0f08,
        0x0082_0402,
        0xbf8c_0000,
        0x7c28_0902,
        0xbf88_0004,
        0x0604_04f2,
        0x8086_8106,
        0xbf07_8206,
        0xbf85_fff7,
        0xbefe_0414,
    ];
    let run = |part: &[u32]| {
        let words = [&PREFIX[..], &TAIL[1..2], part, &TAIL[2..]].concat();
        check(&words, &[[0, 8]]).map_err(|e| e.to_string())
    };
    let module = run(&body).expect("explicit image on live retirement lanes");
    assert!(module.contains(&0x400f6));
    for (site, word, reason) in [
        (2, 0xf080_0f08, "quad"),
        (4, 0xbf8c_0001, "VM completion"),
        (7, 0xbe88_0380, "resource version"),
    ] {
        let original = std::mem::replace(&mut body[site], word);
        assert!(run(&body).unwrap_err().contains(reason));
        body[site] = original;
    }
}

#[test]
fn reject_unproved_image_loop_edges_and_versions() {
    let sample = [SAMPLE[0], SAMPLE[1], 0xbf8c0000];
    let mut body = counted(6, &sample);
    body[4] = 0x8086_8006;
    assert!(compile(&body).unwrap_err().contains("progress"));
    for (extra, reason) in [
        (&[0xbe88_0380][..], "resource"),
        (&[0xf4000500, 0xfa000030][..], "scalar read"),
        (&[0xbf88_0001, 0xbf80_0000][..], "quad"),
    ] {
        let result = compile(&counted(6, &[&sample[..], extra].concat()));
        assert!(result.unwrap_err().contains(reason));
    }
    let sample_offset = [0xf0c0_0f08, 0x0082_0404, 0xbf8c_0000];
    let mut bypass = counted(6, &sample_offset);
    bypass.splice(1..1, [0x7e0a_0280, 0x7e0c_0280, 0x7e08_02ff, 0]);
    assert!(compile(&bypass).unwrap_err().contains("adjacent literal"));
    let skip = [&[0xbf06_8000, 0xbf85_0003][..], &sample].concat();
    assert!(
        compile(&counted(6, &skip))
            .unwrap_err()
            .contains("conditional image")
    );
}
