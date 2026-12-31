//! Child of the authored fast_unit_pin::fixture::unit_store_link test module.
use super::{SLOTS, StoreLinkPin, USERS, bytes, source};
use relift_gpu_amdgpu::lower::fast_body::Pixel;
use std::fs;
use std::path::PathBuf;

#[test]
fn store_pixel_records() {
    let root = PathBuf::from(std::env::var_os("UNIT_PIXEL_RECORDS").unwrap());
    for count in [2u32, 9, 10, 31, 32] {
        let mut channels = [0u32; 4];
        let controls = (0..count).collect::<Vec<_>>();
        for n in 0..count {
            channels[n as usize / 8] |= 1 << (4 * (n % 8) + n % 4);
        }
        let pixel = Pixel {
            channels,
            flat: 0,
            controls: &controls,
            provoking_last: false,
        };
        let (h, code) = source(count);
        let pin = StoreLinkPin::compile(&h, &code, &USERS, SLOTS, false, pixel, false).unwrap();
        let r = pin.record();
        let g = &r.geometry;
        let mut words = vec![g.publication_abi, g.publication_words];
        words.extend([g.scratch_words, r.log_start]);
        words.extend(r.scratch_words);
        words.extend(g.link_key.unwrap());
        assert_eq!(g.link_extension.is_some(), count > 9);
        words.extend(g.link_extension.unwrap_or_default());
        fs::write(root.join(format!("log{count}.meta")), bytes(&words)).unwrap();
        fs::write(root.join(format!("log{count}.vert")), bytes(&g.reader)).unwrap();
        for v in &g.variants {
            let path = root.join(format!("log{count}.{}.spv", v.waves));
            fs::write(path, bytes(&v.compute)).unwrap();
        }
    }
}
