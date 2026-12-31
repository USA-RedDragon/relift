use relift_gpu_amdgpu::Isa;
use relift_gpu_amdgpu::cfg::Graph;
use relift_gpu_amdgpu::lower::fast_images::{Site, Witness, lower};
use relift_gpu_amdgpu::lower::{KAT_WORDS, LowerError};

const LOAD: [u32; 7] = [
    0xf42c0604, 0xfa000040, 0xbf8cc07f, 0xf0000f00, 0x00060c0c, 0xbf8c0000, 0xbf810000,
];
const SIZE: [u32; 8] = [
    0x7e180280, 0xf42c0604, 0xfa000040, 0xbf8cc07f, 0xf0380100, 0x00060c0c, 0xbf8c0000, 0xbf810000,
];

fn island(words: &[u32], path: &[usize], producer: usize) -> Result<Site, LowerError> {
    let graph =
        Graph::decode(Isa::Ps5, words).map_err(|_| LowerError::Unsupported("decode".into()))?;
    lower(&graph, Witness { path, producer })
}

#[test]
fn fast_image_islands() {
    let mut rgb = LOAD;
    rgb[3] = 0xf0000700;
    let mut pair = LOAD;
    pair[3] = 0xf0000308;
    let mut separate = LOAD.to_vec();
    separate[3] = 0xf000090a;
    separate.insert(5, 17);
    for (name, words, tag) in [
        ("load", &LOAD[..], 0x1000f),
        ("rgb", &rgb[..], 0x10007),
        ("pair", &pair[..], 0x10013),
        ("nsa", &separate[..], 0x10019),
        ("size", &SIZE[..], 0x10701),
    ] {
        let producer = usize::from(name == "size");
        let site = island(words, &[0, 1, 2, 3][..producer + 3], producer).unwrap();
        assert_eq!(site.op, tag);
        assert_eq!(
            (site.producer, site.node, site.base),
            (producer, producer + 2, 24)
        );
        let mut code = &site.module[5..];
        let mut ops = Vec::new();
        while let Some(&instruction) = code.first() {
            let count = (instruction >> 16) as usize;
            assert!(count > 0);
            ops.push(instruction & 65535);
            code = &code[count..];
        }
        assert!(ops.contains(&103));
        assert_eq!(ops.contains(&95), name != "size");
        if let Some(dir) = std::env::var_os("RELIFT_FAST_IMAGE_DIR") {
            let dir = std::path::PathBuf::from(dir);
            let bytes: Vec<_> = site.module.into_iter().flat_map(u32::to_le_bytes).collect();
            relift_cache::write_if_changed(&dir.join(format!("{name}.spv")), &bytes).unwrap();
            relift_cache::write_if_changed(&dir.join("words"), KAT_WORDS.to_string().as_bytes())
                .unwrap();
        }
    }
}

#[test]
fn fast_image_near_misses() {
    let path = &[0, 1, 2];
    for bad in [&[0, 2][..], &[1, 2], &[0, 1, 88], &[]] {
        assert!(island(&LOAD, bad, 0).is_err());
    }
    assert!(island(&LOAD, path, 1).is_err());
    let mut clobber = LOAD.to_vec();
    clobber.insert(3, 0xbe9f0380);
    assert!(island(&clobber, &[0, 1, 2, 3], 0).is_err());
    for (index, value) in [
        (0, 0xf40c0604),
        (0, 0xf42c0504),
        (2, 0xbf800000),
        (3, 0xf0000f28),
        (3, 0xf0800f08),
        (3, 0xf0000008),
        (4, 0x00260c0c),
        (4, 0x80060c0c),
        (4, 0x0006ff0c),
        (5, 0xbf800000),
    ] {
        let mut bad = LOAD;
        bad[index] = value;
        assert!(island(&bad, path, 0).is_err(), "load field {index}");
    }
    for (index, value) in [(0, 0x7e180281), (0, 0x7e1a0280), (4, 0xf0380300)] {
        let mut bad = SIZE;
        bad[index] = value;
        assert!(
            island(&bad, &[0, 1, 2, 3], 1).is_err(),
            "query field {index}"
        );
    }
}
