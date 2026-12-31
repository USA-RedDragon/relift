use super::{SLOTS, USERS, UnitPin, input};
use relift_orbis_stage::fast_aot::{PixelBinding, geometry::unit::unitparam::FlatPin};

fn bytes(words: &[u32]) -> Vec<u8> {
    words.iter().flat_map(|w| w.to_le_bytes()).collect()
}

fn geometry(mask: u32) -> (Vec<u8>, Vec<u8>) {
    let (mut h, mut code) = input();
    if mask != 0 {
        h[100..104].copy_from_slice(&0u32.to_le_bytes());
        code.splice(40..40, bytes(&[0xf8000200 | mask, 0x08060504]));
        h[68..72].copy_from_slice(&(code.len() as u32).to_le_bytes());
    }
    (h, code)
}

/// Use the same move-only ordinary PS launch as the point fixture. Export
/// each actual P0 read to its own MRT channel; define all others inline.
fn pixel(mask: u32, suffix: u32) -> PixelBinding {
    let mut code = vec![0xbefc0300];
    for c in 0u32..4 {
        code.push(if mask & (1 << c) != 0 {
            0xc8020002 | (c << 18) | (c << 8)
        } else {
            (if c == 3 { 0x7e0002f2 } else { 0x7e000280 }) | (c << 17)
        });
    }
    code.extend([0xf800180f, 0x03020100, 0xbf810000, suffix]);
    bind(&code)
}

fn bind(code: &[u32]) -> PixelBinding {
    let mut h = [0; 48];
    h[..2].copy_from_slice(&[0x34333231, 24]);
    h[6] = 72;
    h[8] = 112;
    h[16..18].copy_from_slice(&[192, 4 * code.len() as u32]);
    h[22..24].copy_from_slice(&[0x06010000, 4]);
    h[24..36].copy_from_slice(&[0x1c4, 0, 0x1c5, 9, 0x1b3, 2, 0x1b4, 2, 0x1b6, 1, 0x1b8, 0]);
    h[36..44].copy_from_slice(&[8, 0, 9, 0, 10, 0xc0000, 11, 0]);
    PixelBinding::compile(&bytes(&h), &bytes(code)).unwrap()
}

fn pin(output: u32, read: u32, controls: &[u32], last: bool) -> Result<FlatPin, String> {
    let (h, code) = geometry(output);
    FlatPin::compile(&h, &code, &USERS, SLOTS, pixel(read, 0), controls, last)
}

#[test]
fn exact_masks() {
    for mask in [1, 3, 5, 15] {
        let p = pin(mask, mask, &[0x400], false).unwrap();
        let fresh = pin(mask, mask, &[0x400], false).unwrap();
        let row = fresh.record();
        assert_eq!(
            p.verify(std::slice::from_ref(row), fresh.pixel(), &[0x400], false),
            Ok(())
        );
        assert_eq!(row.slots, [SLOTS; 2]);
        let g = &row.geometry;
        assert_eq!(g.link_key, Some([2, 0, 1, mask, 0, 1, 1, mask, 0]));
        assert_eq!(g.link_extension, None);
        assert_eq!(
            (g.publication_abi, g.publication_words, g.scratch_words),
            (2, 1422, 7696)
        );
        assert_eq!(g.variants.each_ref().map(|v| v.waves), [1, 2]);
        assert_ne!(g.variants[0].compute, g.variants[1].compute);
        assert_eq!(&*g.entry_users, &USERS);
        let (h, code) = geometry(mask);
        assert_eq!(
            UnitPin::compile(&h, &code, &USERS, SLOTS).err().as_deref(),
            Some("FAST unit register profile")
        );
        if matches!(mask, 1 | 15) {
            fixtures(&p, mask);
        }
    }
}

#[test]
fn refuse_link() {
    for (output, read, why) in [
        (3, 1, "FAST unit channel mask"),
        (1, 3, "FAST unit channel mask"),
        (0, 1, "FAST unit missing output"),
    ] {
        assert_eq!(
            pin(output, read, &[0x400], false).err().as_deref(),
            Some(why),
            "exact producer mask: {why}"
        );
    }
    for (controls, last, why) in [
        (&[0x401][..], false, "FAST unit input slot"),
        (&[0x440], false, "FAST unit input control"),
        (&[0x400], true, "FAST unit provoking vertex"),
        (&[0], false, "FAST unit smooth input"),
        (&[0x420], false, "FAST unit default input"),
        (&[0x500], false, "FAST unit default input"),
        (&[], false, "FAST unit input count"),
        (&[0x400, 0x401], false, "FAST unit input count"),
    ] {
        assert_eq!(pin(1, 1, controls, last).err().as_deref(), Some(why));
    }
}

#[test]
fn refuse_crossed_pair() {
    let p = pin(1, 1, &[0x400], false).unwrap();
    let row = p.record();
    let rows = std::slice::from_ref(row);
    let smooth = bind(&[
        0xbefc0300, 0xc8080000, 0xc8090001, 0xf800180f, 0x02020202, 0xbf810000,
    ]);
    assert_eq!(
        p.verify(rows, &smooth, &[0x400], false),
        Err("FAST unit smooth input")
    );
    let changed = pixel(1, 1);
    assert_eq!(changed.fragment(), p.pixel().fragment());
    assert_eq!(
        p.verify(rows, &changed, &[0x400], false),
        Err("FAST unit pixel identity")
    );
    assert_eq!(
        p.verify(rows, &pixel(3, 0), &[0x400], false),
        Err("FAST unit channel mask")
    );
    for i in [3, 6, 7] {
        let mut other = row.clone();
        other.geometry.link_key.as_mut().unwrap()[i] ^= 1;
        assert_eq!(
            p.verify(&[other], p.pixel(), &[0x400], false),
            Err("FAST unit metadata")
        );
    }
}

const INDEX: u32 = (1 << 10) | (2 << 20);
const CANARY: u32 = 0xdec0_adde;
const POS: [[f32; 4]; 3] = [
    [-1., -1., 0.25, 1.],
    [3., -1., 0.25, 1.],
    [-1., 3., 0.25, 1.],
];
const COLORS: [[f32; 4]; 3] = [
    [0.25, 0.125, 0.75, 0.875],
    [1., 0., 0., 1.],
    [0., 1., 1., 0.],
];

/// One authored worker, three vertex lanes, primitive zero. Match the
/// independent slot-budget fixture's ABI, including its inactive canaries.
fn fixtures(pin: &FlatPin, mask: u32) {
    let g = &pin.record().geometry;
    let mut abi = vec![0; 80 + 66 * g.rows.len()];
    let length = abi.len() as u32;
    abi[34..38].copy_from_slice(&[0x1000, 0, 4, 7]);
    abi[42..48].copy_from_slice(&[1, length, 1, 9, 0xc0, g.rows.len() as u32]);
    let row = &mut abi[48..];
    row[..10].copy_from_slice(&[127, 0, 0, 0, 0, 0, 0, 0, 511, 511]);
    row[10..19].copy_from_slice(&USERS.map(u32::from));
    row[21..30].copy_from_slice(&[7, 0, 3, 0, 0, 0, 0, 1 << 12, 1]);
    for (&(reg, lanes), v) in g.rows.iter().zip(row[32..].as_chunks_mut::<66>().0) {
        v[..2].copy_from_slice(&[lanes as u32, (lanes >> 32) as u32]);
        v[2..].fill(CANARY);
        for i in 0..3 {
            v[i + 2] = match reg {
                0..=3 => POS[i][reg as usize].to_bits(),
                4..=6 => COLORS[i][reg as usize - 4].to_bits(),
                7 => INDEX,
                8 => COLORS[i][3].to_bits(),
                _ => panic!("unexpected row"),
            };
        }
    }
    let mut scratch = vec![0; 7696];
    let mut result = vec![CANARY; 1422];
    scratch[2..12].copy_from_slice(&[1, 0, 1, 0, 3, 0, 1, 0, 0, 1]);
    scratch[16..18].copy_from_slice(&[1, INDEX]);
    result[512..515].copy_from_slice(&[0, 1, 2]);
    result[896..901].copy_from_slice(&[3, 1, 0, 0, 0]);
    result[901..910].copy_from_slice(&[2, 0, 1, mask, 0, 1, 1, mask, 0]);
    for i in 0..3 {
        let pos = POS[i].map(f32::to_bits);
        let at = 656 + i * 5;
        scratch[at] = 15;
        scratch[at + 1..at + 5].copy_from_slice(&pos);
        result[4 * i..4 * i + 4].copy_from_slice(&pos);
        let at = 1936 + i * 5;
        scratch[at] = mask;
        for (c, value) in COLORS[i].map(f32::to_bits).into_iter().enumerate() {
            if mask & (1 << c) != 0 {
                scratch[at + 1 + c] = value;
                result[910 + 4 * i + c] = value;
            }
        }
    }
    if let Some(dir) = std::env::var_os("RELIFT_UNITPARAM_FIXTURES") {
        let root = std::path::PathBuf::from(dir);
        for (ext, words) in [
            ("spv", g.variants[0].compute.as_ref()),
            ("second", g.variants[1].compute.as_ref()),
            ("reader", g.reader.as_ref()),
            ("fragment", pin.pixel().fragment()),
            ("abi", &abi),
            ("want", &scratch),
            ("pub", &result),
        ] {
            relift_cache::write_if_changed(&root.join(format!("flat{mask}.{ext}")), &bytes(words))
                .unwrap();
        }
    }
}

#[path = "unitlinked.rs"]
mod unitlinked;
