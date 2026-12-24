use relift_ps3_formats::synth::{self, ExportSpec, ImportSpec, Spec};
use relift_ps3_formats::{Error, Ppu, SpuElf, fnid};

const HELLO: &[u8] = include_bytes!("../../guest/tests/ps3/hello_spu_simd.elf");
const IMPORTS: &str = include_str!("../../guest/tests/ps3/imports.txt");

#[test]
fn fnid_pairs_match_the_published_values() {
    assert_eq!(fnid("sys_process_exit"), 0xE6F2_C1E7);
    assert_eq!(fnid("sys_initialize_tls"), 0x7446_80A2);
    assert_eq!(fnid("sys_lwmutex_create"), 0x2F85_C0EF);
}

#[test]
fn fixture_imports_resolve_to_the_listed_names_in_order() {
    let ppu = Ppu::parse(HELLO).expect("fixture");
    let names: Vec<&str> = IMPORTS.lines().filter(|l| !l.is_empty()).collect();
    let index = relift_ps3_formats::fnid::index(names.iter().copied());
    let mut got = Vec::new();
    for lib in &ppu.imports {
        for f in &lib.funcs {
            got.push(
                *index
                    .get(&f.nid)
                    .unwrap_or_else(|| panic!("{}: unresolved FNID {:#010x}", lib.library, f.nid)),
            );
        }
    }
    assert_eq!(got, names);
}

#[test]
fn fixture_header_segments_and_entry() {
    let ppu = Ppu::parse(HELLO).expect("fixture");
    assert!(ppu.os_abi == 0x66 || ppu.os_abi == 0);
    assert!(!ppu.segments.is_empty());
    let (e, t) = (ppu.entry, ppu.toc);
    assert!(
        ppu.segments
            .iter()
            .any(|s| s.executable() && u64::from(e) >= s.vaddr && u64::from(e) < s.vaddr + s.memsz)
    );
    assert_ne!(t, 0);
    assert!(ppu.prx_param.is_some());
    assert!(ppu.proc_param.is_none());
}

#[test]
fn fixture_embeds_a_spu_elf() {
    let ppu = Ppu::parse(HELLO).expect("fixture");
    assert!(!ppu.spu_images.is_empty());
    for s in &ppu.spu_images {
        let again = SpuElf::parse(&HELLO[s.file_offset as usize..]).unwrap();
        assert_eq!(again, s.elf);
        assert!(s.elf.local_store().len() == 0x4_0000);
    }
}

#[test]
fn self_and_sprx_are_refused() {
    let mut b = b"SCE\0".to_vec();
    b.resize(64, 0);
    let e = Ppu::parse(&b).unwrap_err();
    assert_eq!(e, Error::Encrypted);
    assert!(e.to_string().contains("decrypt it to an ELF first"));
}

#[test]
fn non_ppu_inputs_are_refused() {
    assert!(matches!(Ppu::parse(b"nope"), Err(Error::Format(_))));
    let mut b = synth::build(&Spec::default());
    b[19] = 22;
    assert!(matches!(Ppu::parse(&b), Err(Error::Format(_))));
    let mut b = synth::build(&Spec::default());
    b[7] = 3;
    assert!(matches!(Ppu::parse(&b), Err(Error::Format(_))));
    let b = synth::build(&Spec::default());
    assert!(Ppu::parse(&b[..40]).is_err());
}

#[test]
fn synth_round_trips_entry_params_and_tls() {
    let spec = Spec {
        proc_param: Some((0x0047_5001, 1000, 0x10_0000, 0x10_0000)),
        tls: Some((16, 64)),
        bss: 0x100,
        ..Spec::default()
    };
    let ppu = Ppu::parse(&synth::build(&spec)).unwrap();
    assert_eq!((ppu.entry, ppu.toc), (spec.entry, spec.toc));
    let p = ppu.proc_param.unwrap();
    assert_eq!(
        (
            p.sdk_version,
            p.primary_prio,
            p.primary_stacksize,
            p.malloc_pagesize
        ),
        (0x0047_5001, 1000, 0x10_0000, 0x10_0000)
    );
    let t = ppu.tls.unwrap();
    assert_eq!((t.filesz, t.memsz), (16, 64));
    assert_eq!(ppu.segments.len(), 1);
    assert_eq!(ppu.segments[0].memsz, ppu.segments[0].filesz + 0x100);
    assert!(
        ppu.segments[0].readable() && ppu.segments[0].writable() && ppu.segments[0].executable()
    );
}

#[test]
fn os_abi_zero_is_accepted() {
    let spec = Spec {
        os_abi: 0,
        ..Spec::default()
    };
    assert_eq!(Ppu::parse(&synth::build(&spec)).unwrap().os_abi, 0);
}

#[test]
fn synth_round_trips_imports_and_exports() {
    let spec = Spec {
        imports: vec![
            ImportSpec {
                library: "sysPrxForUser".into(),
                funcs: vec!["sys_process_exit".into(), "sys_lwmutex_create".into()],
                vars: vec![0x1234_5678],
            },
            ImportSpec {
                library: "cellSpurs".into(),
                funcs: vec!["cellSpursInitialize".into()],
                vars: vec![],
            },
        ],
        exports: vec![
            ExportSpec {
                library: None,
                funcs: vec![(0x1a2b_3c4d, 0x1_0000)],
                vars: vec![(0x55, 0x1_0200)],
            },
            ExportSpec {
                library: Some("mylib".into()),
                funcs: vec![(1, 0x1_0010), (2, 0x1_0020)],
                vars: vec![],
            },
        ],
        ..Spec::default()
    };
    let (bytes, lay) = synth::build_with_layout(&spec);
    let ppu = Ppu::parse(&bytes).unwrap();
    assert_eq!(ppu.imports.len(), 2);
    assert_eq!(ppu.imports[0].library, "sysPrxForUser");
    let nids: Vec<u32> = ppu.imports[0].funcs.iter().map(|f| f.nid).collect();
    assert_eq!(nids, [fnid("sys_process_exit"), fnid("sys_lwmutex_create")]);
    assert_eq!(u64::from(ppu.imports[0].funcs[0].slot), lay.import_slots[0]);
    assert_eq!(
        ppu.imports[0].funcs[1].slot,
        ppu.imports[0].funcs[0].slot + 4
    );
    assert_eq!(ppu.imports[0].vars[0].nid, 0x1234_5678);
    assert_eq!(ppu.imports[1].library, "cellSpurs");
    assert!(ppu.imports[1].vars.is_empty());
    assert_eq!(ppu.exports.len(), 2);
    assert_eq!(ppu.exports[0].library, "");
    assert_eq!(ppu.exports[0].funcs[0].nid, 0x1a2b_3c4d);
    assert_eq!(ppu.exports[0].vars[0].addr, 0x1_0200);
    assert_eq!(ppu.exports[1].library, "mylib");
    assert_eq!(ppu.exports[1].funcs.len(), 2);
    let prm = ppu.prx_param.unwrap();
    assert!(prm.libstub_start < prm.libstub_end);
}

#[test]
fn synth_embedded_spu_is_found_and_parsed() {
    let code: Vec<u8> = (0..64u8).collect();
    let spu = synth::spu_elf(0x80, &[(0x80, &code, 0x100), (0x1000, &[1, 2, 3, 4], 4)]);
    let spec = Spec {
        blobs: vec![vec![0xaa; 5], spu.clone()],
        ..Spec::default()
    };
    let (bytes, lay) = synth::build_with_layout(&spec);
    let ppu = Ppu::parse(&bytes).unwrap();
    assert_eq!(ppu.spu_images.len(), 1);
    let s = &ppu.spu_images[0];
    assert_eq!(s.addr, lay.blobs[1]);
    assert_eq!(s.len, spu.len());
    assert_eq!(s.elf.entry, 0x80);
    assert_eq!(s.elf.segments.len(), 2);
    assert_eq!(s.elf.segments[0].memsz, 0x100);
    let ls = s.elf.local_store();
    assert_eq!(&ls[0x80..0xc0], &code[..]);
    assert_eq!(&ls[0x1000..0x1004], &[1, 2, 3, 4]);
}

#[test]
fn spu_parse_rejects_bad_images() {
    assert!(SpuElf::parse(b"\x7fELF\x01\x02\x01").is_err());
    let big = synth::spu_elf(0, &[(0x3_ff00, &[0; 16], 0x200)]);
    assert!(SpuElf::parse(&big).is_err());
    let ok = synth::spu_elf(0x40, &[(0x40, &[0; 16], 16)]);
    assert!(SpuElf::looks_like(&ok));
    assert!(SpuElf::parse(&ok).is_ok());
    assert!(SpuElf::parse(&ok[..60]).is_err());
}
