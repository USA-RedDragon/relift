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
    add(&mut catalog, 0x300, &code, 0x88, 0xc0000).expect("native singleton raw buffer");
    let (key, kernel) = catalog.first_key_value().unwrap();
    assert_eq!(key.rsrc2, 0x88);
    assert_eq!(
        (kernel.raw, kernel.pair, kernel.first, kernel.bytes),
        (true, 0, 0, 8)
    );
    let mut changed = code;
    changed[7] = 0x81;
    let err = add(&mut Catalog::new(), 0x300, &changed, 0x88, 0xc0000).unwrap_err();
    assert!(
        err.contains("unsupported wave64 workgroup program"),
        "{err}"
    );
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
    let (len, config, mode) =
        header(&[(0x100, &image)], 0x100, 0x300).expect("one lane with TGID_X");
    assert_eq!(len, shader.len());
    let mut catalog = Catalog::new();
    add(&mut catalog, 0x300, &shader, config, mode).unwrap();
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
        add(&mut catalog, pc, &code, users << 1, 0x8f0000).unwrap();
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
        let err = add(&mut catalog, 256, &bytes(&code), 8, 0x8f0000).unwrap_err();
        assert!(err.contains(reason), "{err}");
    }
}
