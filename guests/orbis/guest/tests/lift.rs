use relift_orbis::{LOAD_BASE, Program, discover, lift, lift_ordered};
use relift_orbis_formats::elf::ET_SCE_DYNEXEC;
use relift_orbis_formats::nid::nid;
use relift_orbis_formats::synth::{self, BASE, ExportSpec, ImportSpec, Spec};

fn spec() -> Spec {
    let mut code = vec![0xCC; 0x40];
    code[0..5].copy_from_slice(&[0xE8, 0x0B, 0x00, 0x00, 0x00]);
    code[5] = 0xC3;
    let disp = (0x40i32 - (0x10 + 6)).to_le_bytes();
    code[0x10..0x12].copy_from_slice(&[0xFF, 0x25]);
    code[0x12..0x16].copy_from_slice(&disp);
    code[0x20..0x23].copy_from_slice(&[0x31, 0xC0, 0xC3]);
    code[0x30..0x35].copy_from_slice(&[0xC5, 0xF5, 0xFE, 0xC2, 0xC3]);
    Spec {
        e_type: ET_SCE_DYNEXEC,
        code,
        entry: 0,
        imports: vec![ImportSpec {
            library: "libkernel".into(),
            library_id: 1,
            module: "libkernel".into(),
            module_id: 1,
            funcs: vec!["sceKernelUsleep".into()],
        }],
        exports: vec![ExportSpec {
            library: "synthetic".into(),
            library_id: 0,
            funcs: vec![("zero".into(), 0x20), ("wide".into(), 0x30)],
        }],
        ..Spec::default()
    }
}

fn at(off: u64) -> u64 {
    LOAD_BASE + BASE + off
}

#[test]
fn invalid_load_ranges_are_rejected_before_allocating() {
    let bytes = synth::build(&spec());
    let elf = relift_orbis_formats::SonyElf::parse(&bytes).unwrap();
    for (addr, file, mem) in [
        (BASE, 64, 32),
        (BASE, u64::MAX, 0),
        (u64::MAX - 4, 1, 8),
        (BASE, 1, 1 << 63),
    ] {
        let mut bad = elf.clone();
        let load = bad
            .segments
            .iter_mut()
            .find(|s| s.kind == relift_orbis_formats::elf::PT_LOAD)
            .unwrap();
        load.vaddr = addr;
        load.filesz = file;
        load.memsz = mem;
        assert!(
            Program::load(bad, &bytes).is_err(),
            "{addr:#x} {file} {mem}"
        );
    }
}

#[test]
fn ps5_relative_relocation_writes_bias_plus_addend_and_checks_the_target() {
    let bytes = synth::build_with_pointers(
        &Spec {
            code: vec![0xc3; 32],
            ps5_tags: true,
            ..Spec::default()
        },
        &[(8, 24)],
    );
    let bias = LOAD_BASE * 3;
    let p = Program::parse_at(&bytes, bias).unwrap();
    assert!(p.ps5);
    assert_eq!(&p.image[8..16], &(bias + BASE + 24).to_le_bytes());
    assert_eq!(p.image[7], 0xc3);
    assert_eq!(p.image[16], 0xc3);
    assert!(p.pointers.contains(&(bias + BASE + 24)));

    let target_bytes = (BASE + 8).to_le_bytes();
    let mut record = [0; 24];
    record[..8].copy_from_slice(&target_bytes);
    record[8] = 8;
    record[16..].copy_from_slice(&(BASE + 24).to_le_bytes());
    let at = bytes
        .windows(record.len())
        .position(|w| w == record)
        .unwrap();
    let load = p.elf.segments.iter().find(|s| s.kind == 1).unwrap();
    for target in [BASE - 1, load.vaddr + load.memsz - 7] {
        let mut bad = bytes.clone();
        bad[at..at + 8].copy_from_slice(&target.to_le_bytes());
        assert!(
            Program::parse_at(&bad, bias).is_err(),
            "bad target {target:#x}"
        );
    }
    let mut bad = bytes;
    bad[at + 12] = 1;
    assert!(
        Program::parse_at(&bad, bias).is_err(),
        "nonzero symbol index"
    );
}

#[test]
fn sparse_self_file_offsets_do_not_allocate_the_holes() {
    let raw = synth::build(&spec());
    let expected = Program::parse(&raw).unwrap();
    for mut bytes in [synth::fake_self(&raw, 0, 0), synth::ps5_self(&raw, 0, 0)] {
        let count = u16::from_le_bytes(bytes[24..26].try_into().unwrap());
        let eh = 32 + 32 * usize::from(count);
        let n = u16::from_le_bytes(bytes[eh + 56..eh + 58].try_into().unwrap());
        for i in 0..usize::from(n) {
            let at = eh + 64 + i * 56 + 8;
            let off = u64::from_le_bytes(bytes[at..at + 8].try_into().unwrap());
            bytes[at..at + 8].copy_from_slice(&(off + (1 << 44)).to_le_bytes());
        }
        let got = Program::parse(&bytes).unwrap();
        assert_eq!(expected.image, got.image);
        assert_eq!(expected.imports, got.imports);
        assert_eq!(expected.entry(), got.entry());
    }
}

fn program() -> Program {
    Program::parse(&synth::build(&spec())).expect("program")
}

#[test]
fn canonical_faults_share_cold_dispatch_without_losing_sites() {
    let raw = synth::build(&Spec {
        code: vec![0x48, 0x01, 0x17, 0x48, 0x01, 0x17, 0xc3],
        ..Spec::default()
    });
    let p = Program::parse(&raw).expect("program");
    let found = discover(&p);
    let mut outputs = Vec::new();
    assert_eq!(found.emit_c(&p, false, None, &mut |f| outputs.push(f)), 0);
    let body = outputs.iter().find(|f| f.name == "shard0000.c").unwrap();
    assert_eq!(body.text.matches("rl_x64_guard_trap(c, mem,").count(), 1);
    assert_eq!(body.text.matches("rl_guard_sites =").count(), 1);
    for pc in [at(0), at(3), at(6)] {
        assert!(body.text.contains(&format!("UINT64_C({pc:#x})")));
    }
}

#[test]
fn entry_exports_and_plt_calls_are_found() {
    let p = program();
    assert_eq!(p.entry(), at(0));
    assert_eq!(p.imports.len(), 1);
    assert_eq!(p.imports[0].slot, at(0x40));
    assert_eq!(p.imports[0].nid.nid, nid("sceKernelUsleep"));
    assert_eq!(p.imports[0].library.as_deref(), Some("libkernel"));
    let d = discover(&p);
    for f in [0, 0x10, 0x20, 0x30] {
        assert!(d.layout.functions.contains_key(&at(f)), "{f:#x}");
    }
    let call = d.library_calls.get(&at(0x10)).expect("PLT call");
    assert_eq!(call.nid.nid, nid("sceKernelUsleep"));
    assert!(d.unresolved.is_empty(), "{:x?}", d.unresolved);
}

#[test]
fn instructions_jaguar_lacks_are_reported() {
    let d = discover(&program());
    assert_eq!(d.unlifted.len(), 1, "{:?}", d.unlifted);
    assert_eq!(d.unlifted[0].at, at(0x30));
    assert_eq!(d.unlifted[0].raw >> 32, 0xC5F5_FEC2);
}

#[test]
fn ps5_tags_or_container_select_zen2_through_emission() {
    let mut s = Spec {
        layout: relift_orbis_formats::Layout::Standard,
        ..spec()
    };
    s.code[0x34..0x3a].copy_from_slice(&[0xC4, 0xE2, 0x73, 0xF6, 0xC1, 0xC3]);
    let plain = synth::build(&s);
    let wrapped = synth::ps5_self(&plain, 0, 0);
    s.ps5_tags = true;
    let tagged = synth::build(&s);
    for bytes in [&wrapped, &tagged] {
        let p = Program::parse(bytes).unwrap();
        for ordered in [false, true] {
            let l = lift_ordered(&p, ordered);
            assert!(l.found.unlifted.is_empty(), "{:?}", l.found.unlifted);
            assert_eq!(l.found.instructions, 8);
            assert_eq!(l.output.undefined, 0);
        }
    }
    for bytes in [&plain, &synth::fake_self(&tagged, 0, 0)] {
        let l = lift(&Program::parse(bytes).unwrap());
        assert_eq!(l.found.unlifted[0].at, at(0x30));
        assert_eq!(l.output.undefined, 1);
    }
}

#[test]
fn a_fake_self_gives_the_same_program() {
    let s = synth::fake_self(&synth::build(&spec()), 0x3800_0000_0000_0011, 0);
    let a = Program::parse(&s).expect("program from fake SELF");
    let b = program();
    assert_eq!(a.image, b.image);
    assert_eq!(a.imports, b.imports);
}

#[test]
fn lifting_emits_c() {
    let l = lift(&program());
    assert_eq!(l.found.instructions, 5);
    assert!(!l.output.files.is_empty());
}

#[test]
fn prelude_shards_and_unit_are_streamed_in_order() {
    for ps5 in [false, true] {
        let p = Program::parse(&synth::build(&Spec {
            ps5_tags: ps5,
            ..spec()
        }))
        .unwrap();
        let d = discover(&p);
        let mut names = Vec::new();
        let mut functions = Vec::new();
        let undefined = d.emit_c(&p, false, None, &mut |f| {
            assert!(!f.text.is_empty());
            names.push(f.name);
            functions.extend(f.fns.into_iter().map(|(pc, _)| pc));
        });
        assert_eq!(names.first().unwrap(), relift_emit::PRELUDE_NAME);
        assert_eq!(names.last().unwrap(), "unit.c");
        assert_eq!(functions, [at(0), at(0x10), at(0x20), at(0x30)]);
        assert_eq!(undefined, usize::from(!ps5));
    }
}

#[test]
fn function_maps_cover_the_code_after_the_entry() {
    for ps5 in [false, true] {
        let p = Program::parse(&synth::build(&Spec {
            code: vec![0x90, 0xc3],
            ps5_tags: ps5,
            ..Spec::default()
        }))
        .unwrap();
        let l = lift(&p);
        let expected = format!(
            "{{ UINT64_C({:#x}), UINT64_C({:#x}), 2u,",
            p.entry(),
            p.entry()
        );
        assert!(c_of(&l).contains(&expected), "{}", c_of(&l));
    }
}

fn c_of(l: &relift_orbis::Lifted) -> String {
    l.output.files.iter().map(|f| f.text.as_str()).collect()
}

/// Ordered, a guest store (`mov [rax], ecx`) lowers to a release store and a
/// load (`mov edx, [rax]`) to an acquire load, on the Jaguar profile too;
/// unordered, neither appears and the C is the plain lift's.
#[test]
fn an_ordered_lift_stores_release_and_loads_acquire() {
    let mut s = spec();
    s.code[0x38..0x3d].copy_from_slice(&[0x89, 0x08, 0x8B, 0x10, 0xC3]);
    s.exports[0].funcs.push(("mem".into(), 0x38));
    let p = Program::parse(&synth::build(&s)).expect("program");
    let on = c_of(&lift_ordered(&p, true));
    assert!(on.contains("rl_stlr("), "{on}");
    assert!(on.contains("rl_ldapr("), "{on}");
    let off = c_of(&lift_ordered(&p, false));
    assert!(
        !off.contains("rl_stlr(") && !off.contains("rl_ldapr("),
        "{off}"
    );
    assert_eq!(off, c_of(&lift(&p)));
}

#[test]
fn a_non_code_entry_is_refused() {
    let mut s = spec();
    s.entry = 0x1000;
    assert!(Program::parse(&synth::build(&s)).is_err());
}

#[test]
fn local_sample_is_found_completely() {
    let Some(path) = std::env::var_os("RELIFT_ORBIS_SAMPLE") else {
        return;
    };
    let p = Program::parse(&std::fs::read(&path).expect("sample")).expect("program");
    let d = discover(&p);
    println!(
        "functions {} instructions {} imports {} library calls {} pointers {} dropped {} unlifted {} unresolved {}",
        d.layout.functions.len(),
        d.instructions,
        p.imports.len(),
        d.library_calls.len(),
        d.pointers,
        d.data_entries,
        d.unlifted.len(),
        d.unresolved.len()
    );
    for u in d.unlifted.iter().take(20) {
        println!("unlifted {:#x} {:016x} {}", u.at, u.raw, u.message);
    }
    for u in d.unresolved.iter().take(20) {
        println!("unresolved {u:#x}");
    }
    assert!(d.instructions > 0);
    assert!(d.unlifted.is_empty());
}

#[test]
fn instruction_stamp_keeps_the_bytes_after_the_stop() {
    let mut s = spec();
    s.code[0x35..0x38].copy_from_slice(&[0x11, 0x22, 0x33]);
    let p = Program::parse(&synth::build(&s)).unwrap();
    let d = discover(&p);
    let stop = d.unlifted.iter().find(|u| u.at == at(0x30)).unwrap();
    assert_eq!(stop.raw, 0xc5f5_fec2_c311_2233);
}
