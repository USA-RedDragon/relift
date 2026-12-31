//! Compile only the authored one-wave chain inputs. No pixel binding or launch match.

use super::{SLOTS, USERS, input};
use relift_orbis_stage::fast_aot::geometry::unit::unit_many::{LinkRecord, ManyPin};
use std::fmt::Write;

#[test]
fn chain_records() {
    let mut out = String::new();
    for n in [2u32, 9, 10, 31] {
        let (mut h, mut body) = input();
        h[100..104].copy_from_slice(&(2 * (n - 1)).to_le_bytes());
        h[240] = 32;
        let mut channels = [0u32; 4];
        let mut exports = Vec::new();
        for i in 0..n {
            let regs = 0x0b0a0908 + i * 0x04040404;
            exports.extend([0xf800020f | (i << 4), regs]);
            channels[(i / 8) as usize] |= 15 << (4 * (i % 8));
        }
        let end = body.len() - 8;
        body.splice(end..end, exports.into_iter().flat_map(u32::to_le_bytes));
        h[68..72].copy_from_slice(&(body.len() as u32).to_le_bytes());
        for (kind, flat) in [("flat", (1 << n) - 1), ("smooth", 0)] {
            let link = LinkRecord {
                channels,
                flat,
                controls: (0..n).map(|i: u32| i | ((flat >> i & 1) << 10)).collect(),
                provoking_last: false,
                packed: false,
            };
            let pin =
                ManyPin::compile(&h, &body, &USERS, SLOTS, false, link.pixel(), false).unwrap();
            let row = pin.record();
            pin.verify(std::slice::from_ref(row), link.pixel(), false)
                .unwrap();
            let g = &row.geometry;
            assert_eq!(g.publication_abi, if n <= 9 { 2 } else { 3 });
            assert_eq!(g.variants[0].waves, 1);
            assert_eq!(g.scratch_words, 16 + 640 * (3 + n.max(9)));
            assert_eq!(
                g.publication_words,
                512 * n + if n <= 9 { 910 } else { 914 }
            );
            assert_eq!(g.rows.len(), 5 + 4 * n as usize);
            write!(out, "static const rl_fast_unit_pin chain_{kind}{n} = {{ .adapter = 1, .contract = 2, .groups = 1, .start_valid = 127, .slots = {{").unwrap();
            assert_eq!(row.slots, SLOTS);
            for _ in &g.variants {
                out.push_str("{ .declared = {3, 1}, .reserved = {3, 1} },");
            }
            out.push_str("},\n");
            crate::candidate::payload(&mut out, g).unwrap();
            out.push_str(";\n");
            if let Some(dir) = std::env::var_os("RELIFT_CHAIN_FIXTURES") {
                for (suffix, words) in [("comp", &g.variants[0].compute), ("vert", &g.reader)] {
                    let path = std::path::PathBuf::from(&dir).join(format!("{kind}{n}.{suffix}"));
                    let bytes: Vec<_> = words.iter().flat_map(|w| w.to_le_bytes()).collect();
                    relift_cache::write_if_changed(&path, &bytes).unwrap();
                }
            }
        }
    }
    if let Some(dir) = std::env::var_os("RELIFT_CHAIN_FIXTURES") {
        let path = std::path::PathBuf::from(dir).join("chain.inc");
        relift_cache::write_if_changed(&path, out.as_bytes()).unwrap();
    }
}
