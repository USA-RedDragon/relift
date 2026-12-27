use super::*;

fn bytes(code: &[u32]) -> Vec<u8> {
    code.iter().copied().flat_map(u32::to_le_bytes).collect()
}

#[test]
fn native_wave64_catalog_keeps_a_bounded_raw_buffer() {
    let code = bytes(&[
        0xe030_0000,
        0x8000_0400,
        0xbf8c_0000,
        0xe070_0004,
        0x8000_0400,
        0xbf81_0000,
    ]);
    let mut catalog = Catalog::new();
    add(&mut catalog, 0x300, &code, 0x88, 0xc0000, [1, 1, 1]).expect("native singleton raw buffer");
    let (key, kernel) = catalog.first_key_value().unwrap();
    assert_eq!(key.rsrc2, 0x88);
    assert_eq!(
        (kernel.raw, kernel.pair, kernel.first, kernel.bytes),
        (true, 0, 0, 8)
    );
    let mut changed = code;
    changed[7] = 0x81;
    let err = add(
        &mut Catalog::new(),
        0x300,
        &changed,
        0x88,
        0xc0000,
        [1, 1, 1],
    )
    .unwrap_err();
    assert!(
        err.contains("unsupported wave64 workgroup program"),
        "{err}"
    );
}

#[test]
fn native_raw_x_grid_proves_disjoint_group_stride() {
    let code = bytes(&[
        0x3402_0082,
        0x7e04_0204,
        0x3404_0489,
        0x4a02_0302,
        0xe030_1000,
        0x8000_0401,
        0xbf8c_0000,
        0xe070_1100,
        0x8000_0401,
        0xbf81_0000,
    ]);
    let (_, program) = reachable(&code).unwrap();
    assert_eq!(program[1].name(), "V_MOV_B32");
    assert_eq!(program[1].field("SRC0"), Some(4));
    assert_eq!(program[2].field("SRC0"), Some(137));
    assert_eq!(program[3].name(), "V_ADD_NC_U32");
    assert_eq!(program[3].field("SRC0"), Some(258));
    assert_eq!(program[3].field("VSRC1"), Some(1));
    let mut catalog = Catalog::new();
    add(&mut catalog, 0x300, &code, 0x88, 0xc0000, [3, 1, 1])
        .expect("native raw copies with a disjoint stride per X workgroup");
    assert_eq!(catalog.len(), 2);
    assert!(
        catalog
            .values()
            .all(|kernel| kernel.raw && kernel.bytes == 268 && kernel.group_stride == 512)
    );
    let mut overlaps = code;
    overlaps[8] = 0x88;
    let err = add(
        &mut Catalog::new(),
        0x300,
        &overlaps,
        0x88,
        0xc0000,
        [3, 1, 1],
    )
    .unwrap_err();
    assert!(err.contains("X groups have overlapping windows"), "{err}");
}

#[test]
fn native_wave64_raw_copy_uses_multiple_low_lanes() {
    let code = bytes(&[
        0x3402_0082,
        0xe030_1000,
        0x8000_0401,
        0xbf8c_0000,
        0xe070_1100,
        0x8000_0401,
        0xbf81_0000,
    ]);
    let (_, program) = reachable(&code).unwrap();
    let mut options = Options::compute_wave(4, [3, 1, 1], 1, 0);
    options.wave64 = true;
    let spv = Isa::Ps5
        .lower(&program, &options)
        .expect("three active lanes of one native wave64 raw copy");
    assert_eq!(spv[0], 0x0723_0203);
}

#[test]
fn native_wave32_header_preserves_exact_local_shape() {
    let mut image = vec![0; 0x400];
    let shader = bytes(&[
        0x3402_0082,
        0xe030_1000,
        0x8000_0401,
        0xbf8c_0000,
        0xe070_1100,
        0x8000_0401,
        0xbf81_0000,
    ]);
    let (_, program) = reachable(&shader).unwrap();
    assert_eq!(program[0].name(), "V_LSHLREV_B32");
    assert_eq!(program[0].field("VDST"), Some(1));
    assert_eq!(program[0].field("VSRC1"), Some(0));
    assert_eq!(program[1].name(), "BUFFER_LOAD_DWORD");
    assert_eq!(program[1].field("OFFEN"), Some(1));
    assert_eq!(program[3].name(), "BUFFER_STORE_DWORD");
    assert_eq!(program[3].field("OFFSET"), Some(256));
    image[..8].copy_from_slice(b"1234\x18\0\0\0");
    image[32..40].copy_from_slice(&64u64.to_le_bytes());
    image[68..72].copy_from_slice(&(shader.len() as u32).to_le_bytes());
    image[92] = 8;
    for (i, (r, v)) in [
        (0x207, 33),
        (0x208, 1),
        (0x209, 1),
        (0x20c, 0),
        (0x20d, 0),
        (0x212, 0xc0000),
        (0x213, 0x88),
        (0x228, 0),
    ]
    .into_iter()
    .enumerate()
    {
        image[96 + 8 * i..104 + 8 * i].copy_from_slice(&bytes(&[r, v]));
    }
    image[0x200..0x200 + shader.len()].copy_from_slice(&shader);
    let (len, rsrc2, mode, threads) = header(&[(0x100, &image)], 0x100, 0x300)
        .expect("a paired native shader header must carry the 33-lane launch shape");
    assert_eq!((len, threads), (shader.len(), [33, 1, 1]));
    let mut catalog = Catalog::new();
    for n in [2, 33] {
        add(&mut catalog, 0x300, &shader, rsrc2, mode, [n, 1, 1]).unwrap();
    }
    assert_eq!(catalog.len(), 3);
    assert!(
        catalog
            .keys()
            .any(|key| key.wave64 && key.threads == [2, 1, 1])
    );
    assert!(
        !catalog
            .keys()
            .any(|key| key.wave64 && key.threads == [33, 1, 1])
    );
    for (key, kernel) in &catalog {
        assert!(kernel.raw);
        assert_eq!(kernel.bytes as u32, 256 + 4 * key.threads[0]);
    }
    let mut overlap = shader;
    overlap[16] = 4;
    overlap[17] = 0x10;
    let err = add(&mut Catalog::new(), 0x300, &overlap, rsrc2, mode, threads).unwrap_err();
    assert!(err.contains("overlapping spans"), "{err}");
}

#[test]
fn ps5_group_store_discovery_keeps_the_tgid_x_abi() {
    let mut image = vec![0; 0x400];
    image[..8].copy_from_slice(b"1234\x18\0\0\0");
    image[32..40].copy_from_slice(&64u64.to_le_bytes());
    image[68..72].copy_from_slice(&24u32.to_le_bytes());
    image[92] = 8;
    for (i, (r, v)) in [
        (0x207, 1),
        (0x208, 1),
        (0x209, 1),
        (0x20c, 0),
        (0x20d, 0),
        (0x212, 0xc0000),
        (0x213, 0x84),
        (0x228, 0),
    ]
    .into_iter()
    .enumerate()
    {
        image[96 + 8 * i..104 + 8 * i].copy_from_slice(&bytes(&[r, v]));
    }
    let shader = bytes(&[
        0x7e000202, 0x34000082, 0x7e020202, 0xdc708000, 0x100, 0xbf810000,
    ]);
    image[0x200..0x200 + shader.len()].copy_from_slice(&shader);
    let (len, config, mode, threads) =
        header(&[(0x100, &image)], 0x100, 0x300).expect("one lane with TGID_X");
    assert_eq!(len, shader.len());
    let mut catalog = Catalog::new();
    add(&mut catalog, 0x300, &shader, config, mode, threads).unwrap();
    let mut output = String::new();
    assert_eq!(emit(&catalog, &mut output).unwrap().1, 1);
    assert!(output.contains(".group_store = true"));
    assert!(output.contains(".rsrc2 = 0x84"));
    for bit in [6, 13, 14, 24, 25, 26, 27, 28, 29, 30] {
        image[148..152].copy_from_slice(&(0x84u32 | (1 << bit)).to_le_bytes());
        assert!(header(&[(0x100, &image)], 0x100, 0x300).is_none());
    }
}

#[test]
fn control_flow_is_bounded_by_file_data() {
    for (code, reason) in [
        (vec![0xbf82_0001, 0xbf81_0000], "outside"),
        (vec![0xbe80_2008], "S_SETPC_B64"),
        (vec![0xbf89_0001, 0xdc70_8000, 0x400, 0xbf81_0000], "inside"),
        (vec![0xbf82_ffff], "backward"),
    ] {
        let err = reachable(&bytes(&code)).unwrap_err();
        assert!(err.contains(reason), "{err}");
    }
    let code = [0xbf82_0001, 0xffff_ffff, 0xbf81_0000];
    let (raw, program) = reachable(&bytes(&code)).unwrap();
    assert_eq!(raw, code);
    assert_eq!(program[2].name(), "S_ENDPGM");
}

#[test]
fn code_and_abi_identify_the_kernel_not_its_address() {
    let code = bytes(&[
        0x7e08_0200,
        0xdc70_8ffc,
        0x20400,
        0xdc70_8008,
        0x20400,
        0xbf81_0000,
    ]);
    let mut catalog = Catalog::new();
    for (pc, users) in [(256, 4), (512, 4), (512, 5)] {
        add(&mut catalog, pc, &code, users << 1, 0x8f0000, [1, 1, 1]).unwrap();
    }
    assert_eq!(catalog.len(), 2);
    for k in catalog.values() {
        assert_eq!((k.pair, k.first, k.bytes), (2, -4, 16));
    }
    for (code, reason) in [
        (vec![0xe070_0010, 0x1402_0a14, 0xbf81_0000], "V# in s[8:11]"),
        (vec![0x7e00_0202, 0xdc70_8000, 0x400, 0xbf81_0000], "v0"),
        (
            vec![0xdc70_8000, 0x400, 0xdc70_8000, 0x20400, 0xbf81_0000],
            "single",
        ),
    ] {
        let err = add(&mut catalog, 256, &bytes(&code), 8, 0x8f0000, [1, 1, 1]).unwrap_err();
        assert!(err.contains(reason), "{err}");
    }
}
