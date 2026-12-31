use super::{catalog_inputs, layered_sample_program};

fn table() -> Vec<u32> {
    let mut body = layered_sample_program(0x7fff_ffff, 0.125);
    let save = body.iter().position(|&w| w == 0xbe94_047e).unwrap();
    body.splice(
        ..save,
        [
            0xf410_0801,
            0xfa00_0010,
            0xbefc_0305,
            0xf408_0400,
            0xfa00_0000,
            0xf404_0301,
            0xfa00_0008,
            0xbf8c_c07f,
            0xf400_1ac6,
            0xfa00_0000,
            0x8f6a_8404,
            0xf428_0208,
            106 << 25,
            0xbf8c_c07f,
        ],
    );
    let fetch = body.iter().position(|&w| w == 0xf000_0128).unwrap();
    body[fetch + 1] |= 8 << 16;
    body[fetch + 4] = 0x004a_0202;
    body
}

const LAUNCH: [u32; 6] = [0x302, 0x302, 5, 0x2c0000, 1 << 24, 2];

#[test]
fn array_fetch_table() {
    let rows = catalog_inputs(&table(), 4, LAUNCH).expect("ordered array fetch");
    let (key, _) = rows.entries.first_key_value().unwrap();
    assert_eq!(rows.arithmetic_channels[&key.code], [0x38, 0, 0, 0]);
    assert_eq!(rows.pixel_snapshots[key].samples, [[0, u32::MAX], [8, 23]]);
    let mut data = String::new();
    rows.emit(&mut data).unwrap();
    rows.emit_indirect(&mut data).unwrap();
    println!("CENTER_BEGIN_0\n{data}CENTER_END_0");
}

#[test]
fn linked_array_fetch_keeps_layer_bound() {
    let mut bad = table();
    assert_eq!(bad[21], 0x360e_089f);
    bad[21] = 0x360e_08bf;
    assert!(super::sampled_catalog(&bad, 5, LAUNCH).is_err());
    let why = super::sampled_catalog(&bad, 4, LAUNCH)
        .err()
        .expect("linked array fetch accepted a six-bit layer");
    assert!(why.starts_with("array fetch unbounded coordinate"), "{why}");
    assert!(
        why.contains("linked array fetch requires bounded coordinates"),
        "{why}"
    );
}

#[test]
fn array_fetch_bounds_and_waits() {
    let p = table();
    for (word, flip) in [
        (0xbefc_0305, 1),
        (0xbefe_0a7e, 1),
        (0x360e_089f, 32),
        (0x360a_0abf, 64),
        (0xf000_0128, 0x100),
        (0x0008_0605, 1),
        (0xbf8c_3f71, 3),
        (0xbf8c_3f70, 1),
        (0xbefe_0414, 2),
    ] {
        let mut bad = p.clone();
        let k = p.iter().position(|&w| w == word).unwrap();
        bad[k] ^= flip;
        assert!(catalog_inputs(&bad, 4, LAUNCH).is_err(), "accepted {k}");
    }
    let x = p.iter().position(|&w| w == 0x360a_0abf).unwrap();
    let layer = p.iter().position(|&w| w == 0x360e_089f).unwrap();
    for case in 0..3 {
        let mut bad = p.clone();
        match case {
            0 => bad[x] = 0x360a_0ac0,
            1 => bad.insert(x + 1, 0x7e0a_0304),
            _ => {
                bad[x] ^= 2 << 17;
                bad[layer] ^= 2 << 17;
            }
        }
        assert_eq!(
            catalog_inputs(&bad, 4, LAUNCH).err().as_deref(),
            Some("array fetch unbounded coordinate")
        );
    }
    let mut plain = super::shifted::image_table(1);
    plain.insert(22, 0x7e10_6708);
    let launch = |w: &[u32]| catalog_inputs(w, 4, [2, 2, 6, 0xc0000, 0, 2]);
    let sqrt = launch(&plain).expect("plain SQRT reads waited image v8");
    assert!(super::sampled_opcode(&sqrt, 57));
    plain.swap(21, 22);
    assert!(
        super::sampled_catalog(&plain, 4, [2, 2, 6, 0xc0000, 0, 2])
            .is_err_and(|e| e.contains("VM completion"))
    );
    let mut pending = p.clone();
    pending[13] = 0xbf80_0000;
    assert!(catalog_inputs(&pending, 4, LAUNCH).is_err());
    for (k, value) in [(0, 2), (3, 0x2f0000), (5, 1), (5, 0x8002)] {
        let mut bad = LAUNCH;
        bad[k] = value;
        assert!(catalog_inputs(&p, 4, bad).is_err());
    }
}
