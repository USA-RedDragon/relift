use super::PixelBinding;

fn bytes(words: &[u32]) -> Vec<u8> {
    words.iter().flat_map(|w| w.to_le_bytes()).collect()
}

fn fixture(name: &str) -> (Vec<u8>, Vec<u8>, Vec<u32>) {
    let flat = matches!(name, "flat" | "clipflat" | "clipfour");
    let mut code = if flat {
        vec![0xbefc0300, 0xc8020002]
    } else if name == "clip" {
        vec![0x7e0002f2; 261]
    } else {
        vec![0x7e0002f2]
    };
    code.extend([0x7e020280, 0x7e0402f2, 0xf800180f, 0x02010100, 0xbf810000]);
    let mut full = code.clone();
    full.extend([0xbf810000, 0x12345678]);
    let mut h = [0u32; 48];
    h[0] = 0x34333231;
    h[1] = 24;
    h[6] = 72;
    h[8] = 112;
    h[16] = 192;
    h[17] = 4 * full.len() as u32;
    h[22] = 0x06010000;
    h[23] = 4;
    for (pair, (reg, value)) in h[24..].as_chunks_mut::<2>().0.iter_mut().zip([
        (0x1c4, 0),
        (0x1c5, 9),
        (0x1b3, 2 * u32::from(flat)),
        (0x1b4, 2 * u32::from(flat)),
        (0x1b6, u32::from(flat)),
        (0x1b8, 0),
        (8, 0),
        (9, 0),
        (10, 0xc0000),
        (11, 0),
    ]) {
        *pair = [reg, value];
    }
    (bytes(&h), bytes(&full), code)
}

#[test]
fn pixel_original_and_executable_are_separate() {
    for name in ["pos", "flat", "clip", "clipflat", "clipfour"] {
        let (mut h, mut data, code) = fixture(name);
        let pin = PixelBinding::compile(&h, &data).unwrap();
        assert_eq!(pin.reachable(), code);
        assert_eq!(bytes(pin.payload()), data);
        assert_eq!(bytes(pin.header()), h);
        assert!(!pin.fragment().is_empty());
        let key = pin.key();
        let flat = code[0] == 0xbefc0300;
        assert_eq!((key.users, key.mode), (0, 0xc0000));
        assert_eq!(key.inputs, 2 * u32::from(flat));
        assert_eq!((key.colour, key.depth_format, key.wave), (9, 0, 64));
        assert_eq!(key.requirements, if flat { 64 } else { 4 });
        if name == "clip" {
            assert!(pin.reachable().len() > 260);
        }
        if let Some(path) = std::env::var_os("PAIR_BIND_FIXTURES") {
            let root = std::path::PathBuf::from(path);
            let raw = [pin.header(), pin.payload(), pin.reachable()].concat();
            let bind = root.join(format!("{name}.bind"));
            let bound = root.join(format!("{name}.bound"));
            relift_cache::write_if_changed(&bind, &bytes(&raw)).unwrap();
            relift_cache::write_if_changed(&bound, &bytes(pin.fragment())).unwrap();
        }
        *data.last_mut().unwrap() ^= 1;
        let alternate = PixelBinding::compile(&h, &data).unwrap();
        assert_ne!(alternate.payload(), pin.payload());
        assert_eq!(alternate.reachable(), pin.reachable());
        assert!(alternate.fragment() == pin.fragment());
        assert!(PixelBinding::compile(&h, &data[..data.len() - 4]).is_err());
        h[43 * 4] ^= 64;
        assert!(PixelBinding::compile(&h, &data).is_err());
        h[43 * 4] ^= 64;
        h[90] = 2;
        assert!(PixelBinding::compile(&h, &data).is_err());
        h[90] = 1;
        h[64] ^= 4;
        assert!(PixelBinding::compile(&h, &data).is_err());
        h[64] ^= 4;
        data.resize(8196, 0);
        h[68..72].copy_from_slice(&8196u32.to_le_bytes());
        assert!(PixelBinding::compile(&h, &data).is_err());
    }
}
