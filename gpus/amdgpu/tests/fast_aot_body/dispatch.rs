use super::*;
use relift_gpu_amdgpu::lower::fast_body::{Pixel, emit_keyed};

#[test]
fn private_dispatch() {
    for (version, count, waves, ranges) in [
        (1, 11, 1, None),
        (2, 11, 2, Some(1)),
        (3, 12, 1, None),
        (4, 32, 2, Some(64)),
    ] {
        let users: Vec<u8> = (0..=count).filter(|&r| r != 3).collect();
        let mut words = if version == 4 {
            extended(false, Extra::Ranges)
        } else {
            program(false)
        };
        let linked = count > 11;
        let banked = version == 3;
        let pixel = linked.then_some(Pixel {
            channels: [1, 0, 0, 0],
            flat: 0,
            controls: &[0],
            provoking_last: false,
        });
        if linked {
            assert_eq!(words.pop(), Some(END));
            words[10] += 20;
            for n in 0_u32..10 {
                words.extend([0xf800020f | (n << 4), 0x0c060b0a]);
            }
            words.push(END);
        }
        if banked {
            let read = words.iter().position(|&w| w == 0xd8d80000).unwrap();
            words.insert(read + 3, 0x7e000000 | 6 << 17 | 46 << 9 | 0x106);
        }
        words.splice(0..0, (10..=count).map(|r: u8| 0xbea80300 | u32::from(r)));
        let config = if linked { 18 } else { 0x80 };
        let controls = output_controls(u32::from(count), false, config);
        let c = Contract::check(graph(&words), controls).unwrap();
        let m = emit_keyed(&c, waves, &users, banked, pixel, ranges).unwrap();
        assert_eq!(m.entry_users, users);
        assert_eq!(m.entry_layout.version, version);
        assert_eq!(m.math_bank, banked);
        let mut meta = vec![
            version,
            waves,
            u32::from(count),
            m.rows.len() as u32,
            ranges.unwrap_or(0),
            m.entry_layout.words,
            m.publication_words,
            m.scratch_words,
            u32::from(banked) * 3,
        ];
        meta.extend(m.link_key.unwrap_or_default());
        meta.extend(m.link_extension.unwrap_or_default());
        meta.extend(users.into_iter().map(u32::from));
        for &(reg, mask) in &m.rows {
            meta.extend([u32::from(reg), mask as u32, (mask >> 32) as u32]);
        }
        let name = format!("dispatch{version}");
        fixture(&name, "meta", &meta);
        fixture(&name, "spv", &m.compute);
        if banked {
            drop(bank());
        }
    }
}
