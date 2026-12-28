use relift_orbis::{Program, discover};
use relift_orbis_formats::{
    elf::PT_GNU_EH_FRAME,
    synth::{self, Spec},
};
fn image(words: &[i32], size: i32, readonly: bool) -> Program {
    let mut code = vec![0x89, 0xf6, 0x48, 0x8d, 0x0d];
    code.extend((0x4000i32 - 9).to_le_bytes());
    code.extend([
        0x48, 0x63, 0x04, 0xb1, 0x48, 0x01, 0xc8, 0xff, 0xe0, 0xb8, 1, 0, 0, 0, 0xc3, 0xb8, 2, 0,
        0, 0, 0xc3, 0xc3,
    ]);
    from_code(code, words, size, readonly)
}
fn from_code(code: Vec<u8>, words: &[i32], size: i32, readonly: bool) -> Program {
    let mut data = vec![];
    for i in words {
        data.extend((i - 0x4000).to_le_bytes());
    }
    Program::parse(&file(code, &data, &[(0, size)], readonly)).unwrap()
}
fn file(mut code: Vec<u8>, data: &[u8], lens: &[(i32, i32)], readonly: bool) -> Vec<u8> {
    code.resize(4096, 0xc3);
    let mut t = vec![1, 0x1b, 0xff, 0xff, 4, 0, 0, 0];
    let cie = t.len();
    t.extend_from_slice(&[
        16, 0, 0, 0, 0, 0, 0, 0, 1, 122, 82, 0, 1, 0x78, 16, 1, 0x1b, 0, 0, 0,
    ]);
    for &(addr, len) in lens {
        t.extend_from_slice(&16u32.to_le_bytes());
        t.extend_from_slice(&((t.len() - cie) as u32).to_le_bytes());
        t.extend_from_slice(&(addr - (4096 + t.len() as i32)).to_le_bytes());
        t.extend_from_slice(&len.to_le_bytes());
        t.extend_from_slice(&[0; 4]);
    }
    t.extend_from_slice(&[0; 4]);
    code.extend(t);
    let mut bytes = synth::build_split(
        &Spec {
            code,
            ..Spec::default()
        },
        data,
    );
    if readonly {
        bytes[124] = 4;
    }
    if lens[0].1 > 0 {
        let n = u16::from_le_bytes(bytes[56..58].try_into().unwrap());
        bytes[56..58].copy_from_slice(&(n + 1).to_le_bytes());
        let j = 64 + n as usize * 56;
        for (i, v) in [
            u64::from(PT_GNU_EH_FRAME) | (4 << 32),
            0x5000,
            synth::BASE + 4096,
            synth::BASE + 4096,
            8,
            8,
            4,
        ]
        .iter()
        .enumerate()
        {
            bytes[j + 8 * i..j + 8 * i + 8].copy_from_slice(&v.to_le_bytes());
        }
    }
    bytes
}
#[test]
fn relative_register_jump_adds_only_in_range_boundaries() {
    let p = image(&[18, 24, 31, 30], 31, true);
    let d = discover(&p);
    let e = p.entry();
    assert_eq!(p.function_ranges(), vec![e..e + 31]);
    assert!(d.layout.functions[&e].tables.is_empty());
    assert!(d.layout.functions.contains_key(&(e + 18)));
    assert!(d.layout.functions.contains_key(&(e + 24)));
    assert!(!d.layout.functions.contains_key(&(e + 30)));
    assert!(!d.layout.functions.contains_key(&(e + 31)));
    assert!(d.unresolved.contains(&(e + 16)));
}

#[test]
fn register_scan_stops_at_a_separately_referenced_object() {
    for (offset, count) in [(8, 2), (10, 2), (12, 3)] {
        let mut code = vec![0x48, 0x8d, 0x15];
        code.extend((0x4000i32 + offset - 7).to_le_bytes());
        code.extend([0x89, 0xf6, 0x48, 0x8d, 0x0d]);
        code.extend((0x4000i32 - 16).to_le_bytes());
        code.extend([
            0x48, 0x63, 0x04, 0xb1, 0x48, 0x01, 0xc8, 0xff, 0xe0, 0xc3, 0xc3, 0xc3,
        ]);
        let p = from_code(code, &[25, 26, 27, 28], 28, true);
        let d = discover(&p);
        let e = p.entry();
        assert!(d.layout.functions[&e].tables.is_empty());
        assert!(d.unresolved.contains(&(e + 23)));
        for i in 0..3 {
            assert_eq!(
                d.layout.functions.contains_key(&(e + 25 + i)),
                i < count,
                "offset {offset} slot {i}"
            );
        }
    }
}

#[test]
fn speculative_words_are_dispatch_only() {
    let p = image(&[18, 24, 19, 30], 31, true);
    let e = p.entry();
    let d = discover(&p);
    let mut other = image(&[18, 31], 31, true);
    let original = discover(&other);
    assert_eq!(d.layout.functions[&e], original.layout.functions[&e]);
    assert!(d.layout.functions.contains_key(&(e + 24)));
    assert!(!d.layout.functions.contains_key(&(e + 19)));
    assert!(!d.layout.functions.contains_key(&(e + 30)));
    other
        .elf
        .dynamic
        .as_mut()
        .unwrap()
        .relr
        .push(e + 0x4000 - other.bias);
    assert!(!discover(&other).layout.functions.contains_key(&(e + 18)));
}
#[test]
fn a_byte_limit_or_missing_metadata_can_only_remove_coverage() {
    for (n, ro) in [(31, false), (0, true), (65537, true)] {
        let p = image(&[18, 24], n, ro);
        let d = discover(&p);
        assert!(!d.layout.functions.contains_key(&(p.entry() + 18)));
        assert!(d.unresolved.contains(&(p.entry() + 16)));
    }
    let mut words = vec![18; 256];
    words.push(24);
    let p = image(&words, 31, true);
    let d = discover(&p);
    assert!(d.layout.functions.contains_key(&(p.entry() + 18)));
    assert!(!d.layout.functions.contains_key(&(p.entry() + 24)));
}
#[test]
fn the_table_base_must_agree_on_both_sides_of_a_branch() {
    for alt in [0x4000i32, 0x4004] {
        let mut code = vec![0x85, 0xff, 0x74, 9, 0x48, 0x8d, 0x0d];
        code.extend((0x4000i32 - 11).to_le_bytes());
        code.extend([0xeb, 7, 0x48, 0x8d, 0x0d]);
        code.extend((alt - 20).to_le_bytes());
        code.extend([
            0x48, 0x63, 0x04, 0xb1, 0x48, 0x01, 0xc8, 0xff, 0xe0, 0xb8, 1, 0, 0, 0, 0xc3, 0xb8, 2,
            0, 0, 0, 0xc3,
        ]);
        let p = from_code(code, &[29, 35, 41], 41, true);
        let d = discover(&p);
        let e = p.entry();
        assert!(d.unresolved.contains(&(e + 27)));
        assert!(d.layout.functions[&e].tables.is_empty());
        for off in [29, 35] {
            assert_eq!(d.layout.functions.contains_key(&(e + off)), alt == 0x4000);
        }
    }
}

fn around_base(before: &[u8], after: &[u8]) -> Program {
    let mut code = before.to_vec();
    code.extend([0x48, 0x8d, 0x0d]);
    code.extend((0x4000i32 - code.len() as i32 - 4).to_le_bytes());
    code.extend(after);
    code.extend([0x48, 0x63, 0x04, 0xb1, 0x48, 0x01, 0xc8, 0xff, 0xe0]);
    let first = code.len() as i32;
    code.extend([0xc3, 0xc3]);
    from_code(code, &[first, first + 1, first + 2], first + 2, true)
}
fn starts(p: &Program) -> bool {
    let d = discover(p);
    let e = p.function_ranges()[0].end;
    assert!(d.unresolved.contains(&(e - 4)));
    d.layout.functions.contains_key(&(e - 2))
}
#[test]
fn calls_kill_only_the_facts_available_before_the_return() {
    let call = [0xe8, 0x60, 0, 0, 0];
    assert!(starts(&around_base(&call, &[])));
    assert!(!starts(&around_base(&[], &call)));
}
#[test]
fn a_back_edge_must_reproduce_the_base() {
    assert!(starts(&around_base(&[], &[0xff, 0xcf, 0x75, 0xfc])));
    assert!(!starts(&around_base(
        &[],
        &[0x85, 0xff, 0x74, 4, 0x31, 0xc9, 0xeb, 0xf8]
    )));
}
#[test]
fn a_landing_pad_after_the_base_has_no_register_facts() {
    let p = around_base(&[], &[]);
    let mut d = discover(&p);
    let e = p.entry();
    let last = p.function_ranges()[0].end;
    assert!(d.layout.functions.remove(&(last - 2)).is_some());
    d.layout.functions.remove(&(last - 1));
    d.layout.functions.get_mut(&e).unwrap().pads.insert(e + 7);
    let stats = relift_analyze::register_continuations(
        &relift_orbis::frontend(&p, false),
        &d.module,
        &mut d.layout,
        &p.function_ranges(),
        &d.unresolved.iter().copied().collect(),
        &|_| true,
    );
    assert!(stats.owners.is_empty());
}
#[test]
fn shared_jump_adds_dispatch_entries_without_inheriting_the_first_base() {
    let mut code = vec![0xeb, 3, 0xc3, 0xc3, 0xc3, 0x48, 0x8d, 0x15];
    code.extend(14i32.to_le_bytes());
    code.extend([0x83, 0xfe, 2, 0x77, 0xf1, 0x89, 0xf6, 0x48, 0x8d, 0x0d]);
    code.extend((0x4000i32 - 26).to_le_bytes());
    code.extend([0x48, 0x63, 0x04, 0xb1, 0x48, 0x01, 0xc8, 0xff, 0xe0, 0xc3]);
    let p = from_code(code, &[2, 3, 4, 35], 36, true);
    let e = p.entry();
    let d = discover(&p);
    let site = e + 33;
    assert_eq!(d.layout.functions[&e].tables[&site].len(), 3);
    let other = &d.layout.functions[&(e + 26)];
    assert!(other.pcs().any(|pc| pc == site));
    assert!(!other.tables.contains_key(&site));
    assert!(d.unresolved.contains(&site));
    assert!(!d.layout.functions.contains_key(&(e + 35)));
    for t in [2, 3, 4] {
        assert!(d.layout.functions.contains_key(&(e + t)));
    }
}

/// Exercise the emitted unit with `bash guests/orbis/guest/tests/absolute/run.sh`.
#[test]
fn relocated_absolute_dispatch_keeps_its_runtime_load() {
    use relift_analyze::EntryKind;
    use relift_guest::RootKind;
    use relift_orbis_formats::elf::{Rela, r};
    let mut code = vec![0x85, 0xff, 0x74, 9, 0x48, 0x8d, 0x0d];
    code.extend((0x4000i32 - 11).to_le_bytes());
    code.extend([0xeb, 7, 0x48, 0x8d, 0x0d]);
    code.extend((0x4010i32 - 20).to_le_bytes());
    code.extend([0xff, 0x24, 0xf1]);
    let mut offsets = Vec::new();
    for value in 1..=4 {
        offsets.push(code.len() as u64);
        code.extend([0xb8, value, 0, 0, 0, 0xc3]);
    }
    let raw = file(code, &[0; 32], &[(0, 47), (64, 1)], false);
    let mut elf = Program::parse(&raw).unwrap().elf;
    for (index, &offset) in offsets.iter().enumerate() {
        elf.dynamic.as_mut().unwrap().rela.push(Rela {
            offset: elf.entry + 0x4000 + 8 * index as u64,
            kind: r::RELATIVE,
            sym: 0,
            addend: (elf.entry + offset) as i64,
        });
    }
    let p = Program::load(elf, &raw).unwrap();
    let e = p.entry();
    let d = discover(&p);
    assert_eq!(p.unwind_roots(), [e, e + 64]);
    assert_eq!(d.pointers, 4);
    assert!(d.unresolved.contains(&(e + 20)));
    assert!(d.layout.functions[&e].tables.is_empty());
    for offset in offsets {
        assert_eq!(
            d.layout.functions[&(e + offset)].kind,
            EntryKind::Root(RootKind::Pointer)
        );
    }
    let stream = std::env::var_os("RELIFT_TEST_ABSOLUTE").is_some();
    let mut bytes = 0;
    let mut dynamic = false;
    let stops = d.emit_c(&p, false, None, &mut |f| {
        if f.name.ends_with(".c") {
            bytes += f.text.len();
            dynamic |= f.text.contains("RL_JUMP(");
        }
        if stream {
            println!("source={}", serde_json::json!([f.name, f.text]));
        }
    });
    assert_eq!(stops, 0);
    assert!(dynamic);
    if stream {
        println!("image={}", serde_json::json!(p.image));
        println!("pointer_entries={} c_bytes={bytes}", d.pointers);
    }
}

#[test]
fn each_relative_jump_can_precede_other_reachable_code() {
    for second in [false, true] {
        let mut code = vec![0x85, 0xff, 0x74, 18];
        for at in [4, 22] {
            if at == 22 && !second {
                code.push(0xc3);
                code.resize(40, 0x90);
                break;
            }
            code.extend([0x89, 0xf6, 0x48, 0x8d, 0x0d]);
            let base = if at == 4 { 0x4000i32 } else { 0x4008 };
            code.extend((base - at - 9).to_le_bytes());
            code.extend([0x48, 0x63, 0x04, 0xb1, 0x48, 0x01, 0xc8, 0xff, 0xe0]);
        }
        code.extend([0xb8, 1, 0, 0, 0, 0xc3, 0xb8, 2, 0, 0, 0, 0xc3]);
        for readonly in [false, true] {
            let p = from_code(code.clone(), &[40, 41, 46 - 8, 52 - 8], 52, readonly);
            let e = p.entry();
            let d = discover(&p);
            let owner = &d.layout.functions[&e];
            assert!(owner.pcs().any(|pc| pc == e + 22));
            assert!(owner.tables.is_empty());
            assert!(d.unresolved.contains(&(e + 20)));
            assert_eq!(d.layout.functions.contains_key(&(e + 40)), readonly);
            assert_eq!(
                d.layout.functions.contains_key(&(e + 46)),
                readonly && second
            );
            for offset in [41, 52] {
                assert!(!d.layout.functions.contains_key(&(e + offset)));
            }
        }
    }
}

#[test]
fn a_guess_inside_an_instruction_keeps_its_own_decode() {
    use relift_analyze::EntryKind;
    let mut code = vec![0x48, 0x8d, 0x15];
    code.extend(19i32.to_le_bytes());
    code.extend([0x89, 0xf6, 0x48, 0x8d, 0x0d]);
    code.extend((0x4000i32 - 16).to_le_bytes());
    code.extend([
        0x48, 0x63, 0x04, 0xb1, 0x48, 0x01, 0xc8, 0xff, 0xe0, 0xb8, 0xc3, 0, 0, 0, 0xc3,
    ]);
    let p = from_code(code, &[25, 26], 31, true);
    let e = p.entry();
    let mut d = discover(&p);
    let guess = &d.layout.functions[&(e + 26)];
    assert_eq!(guess.kind, EntryKind::AddressTaken);
    assert_eq!(guess.pcs().collect::<Vec<_>>(), [e + 26]);
    assert!(d.layout.functions.contains_key(&(e + 25)));
    assert!(d.layout.functions[&e].tables.is_empty());
    assert!(d.unresolved.contains(&(e + 23)));
    d.layout.functions.remove(&(e + 25));
    d.layout.functions.get_mut(&(e + 26)).unwrap().kind = EntryKind::Called;
    let stats = d.add_continuations(&p, false, None);
    assert_eq!(stats.ambiguous, 2);
    assert!(stats.owners.is_empty());
}

#[test]
fn an_external_decode_does_not_decide_a_register_case() {
    let mut code = vec![0x89, 0xf6, 0x48, 0x8d, 0x0d];
    code.extend((0x4000i32 - 9).to_le_bytes());
    code.extend([0x48, 0x63, 0x04, 0xb1, 0x48, 0x01, 0xc8, 0xff, 0xe0]);
    code.extend([0xb8, 0xc3, 0, 0, 0, 0xc3, 0xc3, 0xeb, 0xf8]);
    for readonly in [false, true] {
        let p = from_code(code.clone(), &[18, 19, 24], 25, readonly);
        let e = p.entry();
        let mut d = discover(&p);
        d.layout.functions.remove(&(e + 18));
        let fe = relift_orbis::frontend(&p, false);
        let mut module = d.module.clone();
        module.roots.push(relift_guest::Root {
            addr: e + 25,
            kind: relift_guest::RootKind::Hint,
            name: None,
        });
        let other = relift_analyze::outline_with(&fe, &module, &mut |_| {});
        let neighbor = other.functions[&(e + 25)].clone();
        assert!(neighbor.contains(e + 19));
        d.layout.functions.insert(e + 25, neighbor.clone());
        let old = d.layout.functions.clone();
        let added = d.add_continuations(&p, false, None);
        assert_eq!(added.owners.contains_key(&(e + 18)), readonly);
        assert!(!d.layout.functions.contains_key(&(e + 19)));
        assert!(!d.layout.functions.contains_key(&(e + 24)));
        assert!(
            old.iter()
                .all(|(pc, o)| d.layout.functions.get(pc) == Some(o))
        );
        if readonly {
            let copy = &d.layout.functions[&(e + 18)];
            assert!(copy.tables.is_empty());
            assert_eq!(copy.pcs().collect::<Vec<_>>(), [e + 18, e + 23]);
        }
    }
}

#[test]
fn only_a_nonreturning_interrupt_drops_the_loop_back_edge() {
    for (trap, expected) in [([0xcd, 0x80], true), ([0x0f, 0x05], false)] {
        let mut code = vec![0x48, 0x8d, 0x05];
        code.extend((0x4000i32 - 7).to_le_bytes());
        code.extend([0x31, 0xd2, 0xff, 0xc2, 0x39, 0xfa, 0x73, 4]);
        code.extend(trap);
        code.extend([
            0xeb, 0xf6, 0x44, 0x8d, 0x42, 1, 0x4e, 0x63, 0x04, 0x80, 0x49, 0x01, 0xc0, 0x41, 0xff,
            0xe0,
        ]);
        let first = code.len() as i32;
        code.extend([0xc3, 0xc3]);
        let p = from_code(code, &[first, first + 1, first + 2], first + 2, true);
        let mut d = discover(&p);
        let e = p.entry();
        let t = e + first as u64;
        let owner = &d.layout.functions[&e];
        assert!(owner.contains(e + 15) && owner.contains(e + 17));
        assert!(owner.tables.is_empty());
        assert!(d.unresolved.contains(&(t - 3)));
        assert_eq!(d.layout.functions.contains_key(&t), expected);
        assert_eq!(d.layout.functions.contains_key(&(t + 1)), expected);
        d.layout.functions.remove(&t);
        d.layout.functions.remove(&(t + 1));
        d.layout.functions.get_mut(&e).unwrap().pads.insert(e + 17);
        assert!(d.add_continuations(&p, false, None).owners.is_empty());
    }
}
fn shared_flags(prefix: &[u8], first: u8, last: u8) -> Program {
    let mut code = prefix.to_vec();
    code.extend([first, 32 - prefix.len() as u8 - 2]);
    code.resize(32, 0xc3);
    code.extend([last, 16, 0x48, 0x8d, 0x0d]);
    code.extend((0x4000i32 - 41).to_le_bytes());
    code.extend([0x48, 0x63, 0x14, 0x91, 0x48, 1, 0xca, 0xff, 0xe2]);
    code.resize(128, 0xc3);
    code.extend([0x89, 0xf6, 0x48, 0x8d, 0x0d]);
    code.extend((0x4400i32 - 137).to_le_bytes());
    code.extend([
        0x48, 0x63, 4, 0xb1, 0x48, 1, 0xc8, 0xff, 0xe0, 0xb8, 0xc3, 0, 0, 0, 0xc3, 0xc3,
    ]);
    let mut words: Vec<i32> = (0..256).map(|i| 52 + i % 24).collect();
    words[4] = 147;
    words.extend([146, 152, 256].map(|target| target - 0x400));
    let data = words
        .iter()
        .flat_map(|i| (i - 0x4000).to_le_bytes())
        .collect::<Vec<_>>();
    Program::parse(&file(code, &data, &[(0, 128), (128, 128)], true)).unwrap()
}

#[test]
fn noncontiguous_branches_can_share_an_unsigned_comparison() {
    for prefix in [
        &[0x0f, 0xb6, 0x17, 0x83, 0xfa, 4][..],
        &[0x81, 0xe2, 0xff, 0, 0, 0, 0x83, 0xfa, 4],
        &[0x0f, 0xb6, 0x17, 0x80, 0xfa, 4],
    ] {
        let p = shared_flags(prefix, 0x75, 0x73);
        let e = p.entry();
        let d = discover(&p);
        assert_eq!(d.layout.functions[&e].tables[&(e + 48)].len(), 4);
        assert!(!d.layout.functions[&e].contains(e + 147));
        assert!(d.unresolved.contains(&(e + 144)));
        assert!(d.layout.functions.contains_key(&(e + 146)));
        assert!(d.layout.functions.contains_key(&(e + 152)));
    }
}

#[test]
fn a_shared_comparison_needs_the_same_index_flags_and_path() {
    let byte = &[0x0f, 0xb6, 0x17, 0x80, 0xfa, 4][..];
    for (prefix, first, last) in [
        (
            &[0x0f, 0xb6, 0x17, 0x80, 0xfa, 4, 0x85, 0xc0][..],
            0x75,
            0x73,
        ),
        (
            &[0x0f, 0xb6, 0x17, 0x80, 0xfa, 4, 0x0f, 0xb6, 0x16],
            0x75,
            0x73,
        ),
        (&[0x0f, 0xb6, 0x17, 0x74, 27, 0x80, 0xfa, 4], 0x75, 0x73),
        (byte, 0x73, 0x74),
        (byte, 0x76, 0x7a),
        (&[0x0f, 0xb6, 0x17, 0x83, 0xf9, 4], 0x75, 0x73),
        (byte, 0x75, 0x7d),
        (&[0x0f, 0xb7, 0x17, 0x80, 0xfa, 4], 0x75, 0x73),
    ] {
        let p = shared_flags(prefix, first, last);
        let d = discover(&p);
        let e = p.entry();
        assert!(
            d.layout.functions[&e]
                .tables
                .get(&(e + 48))
                .is_none_or(|v| v.len() > 4)
        );
    }
}

fn joined_index(third: bool, rewrite: bool, back: bool, polarity: u8) -> usize {
    let mut code = vec![0x0f, 0xb6, 0xd1, 0x84, 0xdb, 0x74, 17];
    if third {
        code.extend([0x7a, 39]);
    }
    code.extend([0x80, 0xf9, 3, 0x73, 9]);
    if rewrite {
        code.extend([0x0f, 0xb6, 0xd7]);
    }
    code.extend([0xeb, 42 - code.len() as u8]);
    code.resize(24, 0xc3);
    code.extend([0x80, 0xf9, 5, 0x73, 9]);
    code.resize(44, 0x90);
    code[29..31].copy_from_slice(&[0xeb, 17]);
    code[38] = 0xc3;
    code.extend([0x84, 0xc0, polarity, 16, 0x48, 0x8d, 0x0d]);
    code.extend((0x4000i32 - 55).to_le_bytes());
    code.extend([0x48, 0x63, 0x14, 0x91, 0x48, 1, 0xca, 0xff, 0xe2]);
    code.resize(96, 0xc3);
    if back {
        code[72..74].copy_from_slice(&[0xeb, 230]);
    }
    let words: Vec<_> = (0..256).map(|i| 72 + i % 12).collect();
    let p = from_code(code, &words, 96, true);
    let e = p.entry();
    discover(&p).layout.functions[&e].tables[&(e + 62)].len()
}

#[test]
fn joining_guarded_copies_uses_the_larger_bound() {
    for branch in [0x74, 0x75] {
        assert_eq!(joined_index(false, false, false, branch), 5);
    }
}

#[test]
fn all_edges_into_a_join_need_a_proof() {
    assert_eq!(joined_index(true, false, false, 0x74), 256);
    assert_eq!(joined_index(false, true, false, 0x74), 256);
    assert_eq!(joined_index(false, false, true, 0x74), 256);
}
#[path = "shared/cases.rs"]
mod shared;
#[test]
fn unbounded_entries_are_private_to_their_jump() {
    let p = image(&[18, 24, 31], 31, true);
    let d = discover(&p);
    let e = p.entry();
    let mut unit = String::new();
    let mut shards = String::new();
    d.emit_c(&p, false, None, &mut |f| {
        if f.name == "unit.c" {
            unit = f.text
        } else if f.name.starts_with("shard") {
            shards.push_str(&f.text);
        }
    });
    for t in [e + 18, e + 24] {
        assert!(
            !unit.contains(&format!("{{ UINT64_C({t:#x}),")),
            "callback exposed"
        );
        assert!(shards.contains(&format!("RL_MUSTTAIL return orbis_{t:012x}(c, mem);")));
    }
    assert!(d.unresolved.contains(&(e + 16)));
}

fn prior_bound(prefix: &[u8]) -> usize {
    let mut code = prefix.to_vec();
    code.extend([
        0x83, 0xfe, 1, 0x77, 32, 0x84, 0xc0, 0x74, 24, 0x48, 0x8d, 0x0d,
    ]);
    code.extend((0x4000i32 - code.len() as i32 - 4).to_le_bytes());
    code.extend([0x48, 0x63, 0x04, 0xb1, 0x48, 0x01, 0xc8, 0xff, 0xe0]);
    let jump = code.len() as u64 - 2;
    code.resize(96, 0xc3);
    let p = from_code(code, &[64, 68, 72], 96, true);
    let e = p.entry();
    discover(&p).layout.functions[&e]
        .tables
        .get(&(e + jump))
        .map_or(0, Vec::len)
}
#[test]
fn prior_zero_clears_the_unchecked_high_half() {
    assert_eq!(prior_bound(&[0x89, 0xfe, 0x90]), 2);
    assert_eq!(prior_bound(&[0x8b, 0x37]), 2);
    assert_eq!(prior_bound(&[0x48, 0x89, 0xfe]), 0);
    assert_eq!(prior_bound(&[0x85, 0xc0, 0x74, 2, 0x89, 0xfe]), 0);
    assert_eq!(prior_bound(&[0x89, 0xfe, 0x48, 0x89, 0xc6]), 0);
}
fn shifted_slots(prefix: &[u8], op: &[u8]) -> Vec<u64> {
    let mut code = prefix.to_vec();
    code.extend([0x83, 0xff, 2, 0x77, 48]);
    code.extend(op);
    code.extend([0x84, 0xc0, 0x74, 32, 0x48, 0x8d, 0x0d]);
    code.extend((0x4000i32 - code.len() as i32 - 4).to_le_bytes());
    code.extend([0x48, 0x63, 0x04, 0xb1, 0x48, 0x01, 0xc8, 0xff, 0xe0]);
    let jump = code.len() as u64 - 2;
    code.resize(96, 0xc3);
    let p = from_code(code, &[64, 68, 72, 76], 96, true);
    let e = p.entry();
    discover(&p).layout.functions[&e]
        .tables
        .get(&(e + jump))
        .into_iter()
        .flatten()
        .map(|t| t - e)
        .collect()
}
#[test]
fn copies_and_offsets_keep_only_the_guarded_slots() {
    assert_eq!(shifted_slots(&[], &[0x89, 0xfe]), [64, 68, 72]);
    assert_eq!(
        shifted_slots(&[], &[0x89, 0xfe, 0x83, 0xc6, 1]),
        [68, 72, 76]
    );
    assert_eq!(
        shifted_slots(&[0x83, 0xff, 1, 0x72, 48], &[0x89, 0xfe, 0x83, 0xee, 1]),
        [64, 68]
    );
}
#[test]
fn a_truncated_guard_or_wrapping_offset_cannot_prove_slots() {
    for op in [
        &[0x48, 0x89, 0xfe][..],
        &[0x89, 0xc6],
        &[0x89, 0xfe, 0x83, 0xee, 1],
        &[0x89, 0xfe, 0x83, 0xc6, 0xff],
        &[0x89, 0xfe, 0x01, 0xc6],
    ] {
        assert!(shifted_slots(&[], op).is_empty());
    }
}

fn logical_slots(amount: Option<u8>, op: &[u8], last: i32) -> (Vec<u64>, bool) {
    let mut code = vec![0x48, 0x31, 0xfe];
    if let Some(n) = amount {
        code.extend([0xb9, n, 0, 0, 0]);
    }
    code.extend(op);
    code.extend([0x48, 0x8d, 0x0d]);
    code.extend((0x4000i32 - code.len() as i32 - 4).to_le_bytes());
    code.extend([0x48, 0x63, 0x04, 0xb1, 0x48, 0x01, 0xc8, 0xff, 0xe0]);
    let jump = code.len() as u64 - 2;
    code.resize(96, 0xc3);
    let p = from_code(code, &[64, 68, 72, last], 96, true);
    let e = p.entry();
    let found = discover(&p);
    let body = &found.layout.functions[&e];
    (
        body.tables
            .get(&(e + jump))
            .into_iter()
            .flatten()
            .map(|t| t - e)
            .collect(),
        found.unresolved.contains(&(e + jump)),
    )
}
#[test]
fn logical_slots_register() {
    assert_eq!(
        logical_slots(Some(30), &[0xd3, 0xee], 76),
        (vec![64, 68, 72, 76], false)
    );
}
#[test]
fn logical_slots_masked() {
    assert_eq!(
        logical_slots(Some(62), &[0xd3, 0xee], 76),
        (vec![64, 68, 72, 76], false)
    );
}
#[test]
fn logical_slots_wide() {
    assert_eq!(
        logical_slots(Some(62), &[0x48, 0xd3, 0xee], 76),
        (vec![64, 68, 72, 76], false)
    );
}
#[test]
fn logical_slots_refusals() {
    for (amount, op, last) in [
        (Some(30), &[0xd3, 0xfe][..], 76),
        (None, &[0xd3, 0xee], 76),
        (Some(2), &[0xd3, 0xee], 76),
        (Some(30), &[0xd3, 0xee], 0x20000),
    ] {
        assert_eq!(logical_slots(amount, op, last), (vec![], true));
    }
}
