use relift_analyze::EntryKind;
use relift_orbis::{Program, discover};
use relift_orbis_formats::synth::{self, Spec};
#[test]
fn only_a_reachable_source_can_force_call_and_address_roots() {
    for proven in [true, false] {
        for reachable in [false, true] {
            let mut code = vec![0x0f, 0xb6, 0x17, 0x83, 0xfa, 4, 0x75, 24];
            code.resize(32, 0xc3);
            code.extend([0x73, 16, 0x48, 0x8d, 0x0d]);
            code.extend((0x4000i32 - 41).to_le_bytes());
            code.extend([0x48, 0x63, 0x14, 0x91, 0x48, 1, 0xca, 0xff, 0xe2]);
            if !proven {
                code[32..34].copy_from_slice(&[0x90, 0x90]);
            }
            code.resize(80, 0xc3);
            code.extend([0x48, 0x8d, 0x05]);
            code.extend((120i32 - 87).to_le_bytes());
            code.push(0xe8);
            code.extend((124i32 - 92).to_le_bytes());
            code.resize(160, 0xc3);
            let mut slots = vec![52i32; 256];
            slots[if reachable { 3 } else { 5 }] = 80;
            let inputs = (0..=u8::MAX)
                .filter(|&x| x != 4 && (!proven || x < 4) && slots[usize::from(x)] == 80)
                .count();
            let data = slots
                .iter()
                .flat_map(|x| (x - 0x4000).to_le_bytes())
                .collect::<Vec<_>>();
            let mut bytes = synth::build_split(
                &Spec {
                    code,
                    ..Spec::default()
                },
                &data,
            );
            bytes[124] = 4;
            let p = Program::parse(&bytes).unwrap();
            let e = p.entry();
            let d = discover(&p);
            let f = &d.layout.functions;
            let slots = f[&e].tables[&(e + 48)].len();
            let call = f
                .get(&(e + 124))
                .is_some_and(|o| o.kind == EntryKind::Called);
            let address = f
                .get(&(e + 120))
                .is_some_and(|o| o.kind == EntryKind::AddressTaken);
            assert_eq!(f.len(), if inputs == 0 { 1 } else { 3 });
            assert_eq!(slots, if proven { 4 } else { 256 });
            assert_eq!(call, inputs != 0);
            assert_eq!(address, inputs != 0);
        }
    }
}
fn guard(width: u8, op: u8, taken: bool, replace: bool, bypass: bool) -> (usize, usize) {
    let mut code = match width {
        8 => vec![0x0f, 0xb6, 0x17],
        16 => vec![0x0f, 0xb7, 0x17],
        _ => vec![],
    };
    if bypass && taken {
        code.extend([0x83, 0xf8, 1, 0x72, 22]);
    } else if bypass {
        code.extend([0x85, 0xc0, 0x74, 25]);
    }
    code.resize(if replace { 24 } else { 27 }, 0x90);
    match width {
        8 => code.extend([0x80, 0xfa, 4]),
        16 => code.extend([0x66, 0x83, 0xfa, 4]),
        _ => code.extend([0x48, 0x83, 0xfa, 4]),
    };
    if replace {
        code.extend([0x0f, 0xb6, 0x16]);
    }
    code.extend([op, if taken { 2 } else { 16 }]);
    if taken {
        code.extend([0xc3, 0xc3]);
    }
    code.extend([0x48, 0x8d, 0x0d]);
    code.extend((0x4000i32 - code.len() as i32 - 4).to_le_bytes());
    code.extend([0x48, 0x63, 0x14, 0x91, 0x48, 1, 0xca, 0xff, 0xe2]);
    let jump = code.len() as u64 - 2;
    code.resize(96, 0xc3);
    let data = (0..256i32)
        .flat_map(|x| (64 + x % 16 - 0x4000).to_le_bytes())
        .collect::<Vec<_>>();
    let mut bytes = synth::build_split(
        &Spec {
            code,
            ..Spec::default()
        },
        &data,
    );
    bytes[124] = 4;
    let p = Program::parse(&bytes).unwrap();
    let e = p.entry();
    let d = discover(&p);
    (
        d.layout.functions[&e]
            .tables
            .get(&(e + jump))
            .map_or(0, Vec::len),
        d.layout.functions.len(),
    )
}
#[test]
fn only_unsigned_upper_edges_on_the_unchanged_byte_narrow_the_table() {
    let rows = [
        (0x77, false, false, false, 5),
        (0x73, false, false, false, 4),
        (0x72, true, false, false, 4),
        (0x76, true, false, false, 5),
        (0x7f, false, false, false, 256),
        (0x7d, false, false, false, 256),
        (0x7c, true, false, false, 256),
        (0x7e, true, false, false, 256),
        (0x73, false, true, false, 256),
        (0x73, false, false, true, 256),
        (0x72, true, false, true, 256),
        (0x75, true, false, false, 256),
        (0x74, false, false, false, 256),
    ];
    let actual = rows.map(|(op, taken, replace, bypass, _)| guard(8, op, taken, replace, bypass));
    assert!(actual.iter().all(|r| r.1 == 1));
    assert_eq!(actual.map(|(slots, _)| slots), rows.map(|r| r.4));
}
#[test]
fn signed_or_punctured_wide_domains_do_not_prove_a_table_prefix() {
    for width in [16, 64] {
        let actual =
            [0x77, 0x73, 0x7f, 0x7d, 0x74].map(|op| guard(width, op, false, false, false).0);
        assert_eq!(actual, [5, 4, 0, 0, 0], "{width}");
    }
}
