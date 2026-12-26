use super::*;

fn bytes(code: &[u32]) -> Vec<u8> {
    code.iter().copied().flat_map(u32::to_le_bytes).collect()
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
        add(&mut catalog, pc, &code, users, 0x8f0000).unwrap();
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
        let err = add(&mut catalog, 256, &bytes(&code), 4, 0x8f0000).unwrap_err();
        assert!(err.contains(reason), "{err}");
    }
}
