use super::{SLOTS, USERS, input};
use relift_gpu_amdgpu::lower::{fast_aot::Obligation, fast_body::Pixel};
use relift_orbis_stage::fast_aot::geometry::unit::unit_store_link::{
    StoreLinkPin, StoreLinkRecord,
};

fn bytes(words: &[u32]) -> Vec<u8> {
    words.iter().flat_map(|w| w.to_le_bytes()).collect()
}

fn source(count: u32) -> (Vec<u8>, Vec<u8>) {
    let (mut h, mut code) = input();
    let mut tail = Vec::new();
    for i in 0..count {
        tail.extend([
            0xf800020f | i << 4,
            if i == 0 { 0x09080604 } else { 0x09080406 },
        ]);
    }
    code.splice(40..40, bytes(&tail));
    code.splice(
        0..0,
        bytes(&[
            0xbefe04c1, 0xf4080402, 0xfa000000, 0xbf8cc07f, 0x7da40a80, 0xbf880006, 0x7e200206,
            0x7e220207, 0x7e240208, 0x7e260209, 0xe07c2000, 0x80041110,
        ]),
    );
    h[100..104].copy_from_slice(&(2 * (count - 1)).to_le_bytes());
    h[68..72].copy_from_slice(&(code.len() as u32).to_le_bytes());
    (h, code)
}

fn pixel() -> Pixel<'static> {
    Pixel {
        channels: [0x11, 0, 0, 0],
        flat: 3,
        controls: &[0x400, 0x401],
        provoking_last: false,
    }
}

fn pin(count: u32, bank: bool) -> StoreLinkPin {
    let (h, code) = source(count);
    StoreLinkPin::compile(&h, &code, &USERS, SLOTS, bank, pixel(), false)
        .expect("authored linked log")
}

#[test]
fn extended_store_header() {
    use relift_orbis_stage::fast_aot::geometry::GeometryPin;
    let (h, code) = source(2);
    let h = super::unit_many::extended(h);
    let compile = |h: &[u8], code: &[u8]| {
        StoreLinkPin::compile(h, code, &USERS, SLOTS, false, pixel(), false)
    };
    let pin = compile(&h, &code).expect("extended unit store projection");
    let g = &pin.record().geometry;
    assert_eq!(bytes(&g.header), h);
    assert_eq!(g.context[&0x2ab], 17);
    assert!(g.required.ends_with(&[
        Obligation::StoreReadDisjointness,
        Obligation::StoreOrderAndCommit,
        Obligation::UnknownContextEffect,
    ]));
    assert_eq!(
        GeometryPin::compile(&h, &code, &USERS, false, None, None)
            .err()
            .as_deref(),
        Some("context_launch")
    );
    let n = h.len();
    for (at, reason) in [
        (n - 28, "unit_onchip"),
        (n - 20, "unit_max_output"),
        (n - 4, "unit_max_vertices"),
    ] {
        let mut bad = h.clone();
        bad[at] += 1;
        assert_eq!(compile(&bad, &code).err().as_deref(), Some(reason));
    }
    let mut point = h.clone();
    point[n - 28..n - 24].copy_from_slice(&0x400801u32.to_le_bytes());
    point[n - 20..n - 16].copy_from_slice(&128u32.to_le_bytes());
    point[n - 4..].copy_from_slice(&128u32.to_le_bytes());
    assert_eq!(compile(&point, &code).err().as_deref(), Some("unit_onchip"));
    let mut missing = h.clone();
    missing.copy_within(n - 8.., n - 16);
    missing[91] -= 1;
    assert_eq!(
        compile(&missing, &code).err().as_deref(),
        Some("context_missing")
    );
    let mut no_store = h;
    let body = &code[48..];
    no_store[68..72].copy_from_slice(&(body.len() as u32).to_le_bytes());
    assert_eq!(
        compile(&no_store, body).err().as_deref(),
        Some("FAST store site count")
    );
}

#[test]
fn linked_log() {
    let p = pin(2, false);
    let fresh = pin(2, false);
    let r = fresh.record();
    assert_eq!(p.verify(std::slice::from_ref(r), pixel(), false), Ok(()));
    assert_eq!(r.geometry.link_key, Some([2, 0, 2, 255, 0, 2, 3, 17, 0]));
    assert_eq!(r.geometry.link_extension, None);
    assert_eq!(r.scratch_words, [8272, 8848]);
    assert_eq!(r.log_start, 1934, "log must follow both PARAM planes");
    assert_eq!(r.geometry.publication_words, 3343);
    assert_eq!(r.geometry.entry_users.as_ref(), USERS);
    assert!(r.geometry.required.ends_with(&[
        Obligation::StoreReadDisjointness,
        Obligation::StoreOrderAndCommit
    ]));
    assert_eq!(p.check_device(4, 4, 12, 8), Ok(()));
    for w in [1, 2] {
        for fault in [false, true] {
            fixture(r, w, fault);
        }
    }
}

const VIEW_2D: [u32; 6] = [
    0xf40c0602, 0xfa000020, 0xbf8cc07f, 0xf0000108, 0x00060600, 0xbf8c3f70,
];
const VIEW_1D: [u32; 6] = [
    0xf40c0602, 0xfa000040, 0xbf8cc07f, 0xf0000100, 0x00060800, 0xbf8c3f70,
];

fn with_images(count: u32, before: &[u32], after: &[u32]) -> Result<StoreLinkPin, String> {
    let (mut h, mut code) = source(count);
    code.splice(80..80, bytes(after));
    code.splice(16..16, bytes(before));
    h[68..72].copy_from_slice(&(code.len() as u32).to_le_bytes());
    StoreLinkPin::compile(&h, &code, &USERS, SLOTS, true, pixel(), false)
}

#[test]
fn linked_images() {
    for (name, count, before, after, mask) in [
        ("early", 2, &VIEW_2D[..], &[][..], 2u32),
        ("later", 2, &[][..], &VIEW_1D[..], 1),
        ("both", 12, &VIEW_2D[..], &VIEW_1D[..], 3),
    ] {
        let p = with_images(count, before, after).expect("linked image projection");
        let r = p.record();
        let g = &r.geometry;
        let baseline = pin(count, true);
        let plain = baseline.record();
        assert_eq!((g.images, g.image_capacity), (mask, 4));
        assert_eq!(g.math, Some([3, 1, 2]));
        assert_eq!(g.required, plain.geometry.required);
        assert!(g.required.ends_with(&[
            Obligation::StoreReadDisjointness,
            Obligation::StoreOrderAndCommit,
        ]));
        assert_eq!(r.log_start, plain.log_start);
        assert_eq!(r.scratch_words, plain.scratch_words);
        assert_eq!(g.publication_words, plain.geometry.publication_words);
        assert_eq!(g.reader, plain.geometry.reader);
        assert_eq!(p.verify(std::slice::from_ref(r), pixel(), false), Ok(()));
        for v in &g.variants {
            let entry = v.entry;
            assert_eq!(entry.images, 48 + v.waves * entry.stride);
            assert_eq!(entry.ranges, entry.images + 2 + 48 * mask.count_ones());
            assert_eq!(entry.words, entry.ranges);
            if let Some(dir) = std::env::var_os("RELIFT_STORELINK_FIXTURES") {
                let path = std::path::PathBuf::from(dir).join(format!("{name}{}.spv", v.waves));
                relift_cache::write_if_changed(&path, &bytes(&v.compute)).unwrap();
            }
        }
    }
}

#[test]
fn image_identity() {
    let p = with_images(2, &VIEW_2D, &[]).unwrap();
    let record = p.record();
    let refused = |offer| {
        assert_eq!(
            p.verify(&[offer], pixel(), false),
            Err("FAST linked log identity")
        );
    };
    let mut missing = record.clone();
    missing.geometry.images = 0;
    refused(missing);
    let mut short = record.clone();
    short.geometry.image_capacity -= 1;
    refused(short);
    let mut wrong = record.clone();
    wrong.geometry.images = 1;
    refused(wrong);
    let mut swapped = record.clone();
    let module = &mut swapped.geometry.variants[1].compute;
    let mut at = 5;
    let mut slots = Vec::new();
    while at < module.len() {
        let words = (module[at] >> 16) as usize;
        assert_ne!(words, 0);
        if module[at] == (4 << 16 | 71)
            && module[at + 2] == 33
            && (7..=10).contains(&module[at + 3])
        {
            slots.push(at + 3);
        }
        at += words;
    }
    assert_eq!(
        slots.iter().map(|&i| module[i]).collect::<Vec<_>>(),
        [7, 8, 9, 10]
    );
    module.swap(slots[0], slots[1]);
    refused(swapped);
}

/// A private issue cannot make a subsequent image view observe guest writes.
/// Even a full ordinary wait leaves disjointness and publication unresolved.
#[test]
fn store_then_image() {
    let compile = |wait: &[u32], retire: bool| {
        let (mut h, mut code) = source(2);
        let mut tail = wait.to_vec();
        tail.extend_from_slice(&VIEW_2D[3..5]);
        if retire {
            tail.push(VIEW_2D[5]);
        }
        code.splice(48..48, bytes(&tail));
        code.splice(16..16, bytes(&VIEW_2D[..3]));
        h[68..72].copy_from_slice(&(code.len() as u32).to_le_bytes());
        StoreLinkPin::compile(&h, &code, &USERS, SLOTS, true, pixel(), false)
    };
    for wait in [&[][..], &[0xbf8c0000][..]] {
        let p = compile(wait, true).unwrap();
        let r = p.record();
        assert_eq!(r.geometry.images, 2);
        assert!(r.geometry.required.ends_with(&[
            Obligation::StoreReadDisjointness,
            Obligation::StoreOrderAndCommit,
        ]));
        let mut bad = r.clone();
        bad.geometry
            .required
            .retain(|d| *d != Obligation::StoreReadDisjointness);
        assert_eq!(
            p.verify(&[bad], pixel(), false),
            Err("FAST linked log identity")
        );
        assert_eq!(
            compile(wait, false).err().as_deref(),
            Some("FAST wait vmRead")
        );
    }
    assert_eq!(
        compile(&[0xbbfd0000], true).err().as_deref(),
        Some("FAST readiness effect")
    );
}

#[test]
fn image_rejections() {
    let mut wrong = VIEW_2D;
    wrong[3] = 0xf0000138;
    assert_eq!(
        with_images(2, &wrong, &[]).err().as_deref(),
        Some("FAST LOAD dimension")
    );
    let mut pending = VIEW_2D;
    pending[2] = 0xbf800000;
    assert_eq!(
        with_images(2, &pending, &[]).err().as_deref(),
        Some("FAST wait scalarRead")
    );
    assert_eq!(
        with_images(2, &VIEW_2D[..5], &[]).err().as_deref(),
        Some("FAST wait vmRead")
    );
}

#[test]
fn compiler_layout_boundaries() {
    use relift_gpu_amdgpu::cfg::Graph;
    use relift_gpu_amdgpu::lower::fast_aot::{Contract, Controls};
    use relift_gpu_amdgpu::lower::fast_body::emit_unit_keyed;
    use relift_gpu_amdgpu::{Isa, lower::Options};

    for count in [2, 9, 10, 32] {
        let p = pin(count, true);
        let r = p.record();
        let g = &r.geometry;
        let controls = Controls::unit_from_tables(2, Contract::WAVE, &g.sh, &g.context).unwrap();
        let graph = Graph::decode(Isa::Ps5, &g.payload).unwrap();
        let c = Contract::check_unit_store_log(&g.payload, &graph, controls, 128).unwrap();
        let exports = c
            .open()
            .exports
            .iter()
            .map(|e| {
                let i = c.graph().graph().nodes[e.node].inst;
                [i.raw[0], i.raw[1]]
            })
            .collect::<Vec<_>>();
        let ps = pixel();
        let links = Options::fast_links(
            if count <= 9 { 2 } else { 3 },
            [1, 4, 0, 2 * (count - 1)],
            &exports,
            ps.channels,
            ps.flat,
            ps.controls,
            false,
        )
        .unwrap();
        assert_eq!(r.log_start, links.words());
        for (i, waves) in [1, 2].into_iter().enumerate() {
            let module = emit_unit_keyed(&c, waves, &USERS, true, Some(ps), None, SLOTS).unwrap();
            assert_eq!(module.scratch_words, links.scratch_words() + waves * 64 * 9);
            assert_eq!(module.scratch_words, r.scratch_words[i]);
            assert_eq!(module.publication_words, links.words() + 1 + 128 * 11);
            assert_eq!(module.publication_words, g.publication_words);
            assert_eq!(module.compute.as_slice(), g.variants[i].compute.as_ref());
        }
    }
}

#[test]
fn extended_log_and_device() {
    let p = pin(10, true);
    let r = p.record();
    assert_eq!(r.geometry.math, Some([3, 1, 2]));
    assert_eq!(r.geometry.publication_abi, 3);
    assert_eq!(r.geometry.link_extension, Some([0; 4]));
    assert_eq!(r.log_start, 914 + 10 * 512);
    assert_eq!(r.scratch_words, [8272 + 640, 8848 + 640]);
    assert_eq!(
        p.check_device(4, 5, 12, 8),
        Err("FAST maxPerStageDescriptorStorageBuffers")
    );
    assert_eq!(
        p.check_device(5, 4, 12, 8),
        Err("FAST maxDescriptorSetStorageBuffers")
    );
    assert_eq!(
        p.check_device(5, 5, 11, 8),
        Err("FAST maxVertexOutputComponents")
    );
    assert_eq!(
        p.check_device(5, 5, 12, 7),
        Err("FAST maxFragmentInputComponents")
    );
    assert_eq!(p.check_device(5, 5, 12, 8), Ok(()));
}

#[test]
fn mismatched_log() {
    let p = pin(2, false);
    let r = p.record();
    for alter in [
        (|v: &mut StoreLinkRecord| v.log_start = 901) as fn(&mut StoreLinkRecord),
        |v| v.scratch_words[1] = v.scratch_words[0],
        |v| v.geometry.publication_words -= 1,
        |v| {
            v.geometry
                .required
                .retain(|x| *x != Obligation::StoreReadDisjointness)
        },
        |v| v.geometry.required.reverse(),
        |v| v.geometry.variants[1].compute[0] ^= 1,
        |v| v.geometry.reader[0] ^= 1,
        |v| *v.geometry.payload.last_mut().unwrap() ^= 1,
    ] {
        let mut v = r.clone();
        alter(&mut v);
        assert_eq!(
            p.verify(&[v], pixel(), false),
            Err("FAST linked log identity")
        );
    }
    let rows = std::slice::from_ref(r);
    assert_eq!(p.verify(rows, pixel(), true), Err("FAST many packing"));
    assert_eq!(
        p.verify(
            rows,
            Pixel {
                controls: &[0x401, 0x400],
                ..pixel()
            },
            false
        ),
        Err("FAST many controls")
    );
    assert_eq!(
        p.verify(&[], pixel(), false),
        Err("FAST missing linked log")
    );
    assert_eq!(
        p.verify(&[r.clone(), r.clone()], pixel(), false),
        Err("FAST ambiguous linked logs")
    );
}

#[test]
fn refused_source() {
    let (h, mut code) = source(2);
    let compile =
        |c: &[u8]| StoreLinkPin::compile(&h, c, &USERS, SLOTS, false, pixel(), false).err();
    code[40] ^= 1;
    assert_eq!(compile(&code).as_deref(), Some("FAST store controls"));
    code[40] ^= 1;
    let mut image = code.clone();
    image[4..12].copy_from_slice(&bytes(&[0xf038_0108, 0x0006_0600]));
    assert_eq!(compile(&image).as_deref(), Some("FAST linked log images"));
    code[16..20].copy_from_slice(&0xbf85ffffu32.to_le_bytes());
    assert_eq!(compile(&code).as_deref(), Some("FAST linked log cyclic"));
}

const POS: [[f32; 4]; 3] = [
    [-1., -1., 0.25, 1.],
    [3., -1., 0.25, 1.],
    [-1., 3., 0.25, 1.],
];
const COLOR: [[f32; 4]; 3] = [[0.25, 0.75, 0.5, 1.], [0., 1., 1., 0.], [1., 0., 0., 1.]];
const CANARY: u32 = 0xdec0_adde;

fn entry(r: &StoreLinkRecord, waves: u32, index: u32) -> Vec<u32> {
    let rows = &r.geometry.rows;
    let stride = 32 + 66 * rows.len();
    let words = 48 + waves as usize * stride;
    let mut abi = vec![0; words];
    abi[34..38].copy_from_slice(&[0x1000, 0, 16, 7]);
    abi[42..48].copy_from_slice(&[1, words as u32, waves, 9, 0xc0, rows.len() as u32]);
    for (worker, wave) in abi[48..].chunks_mut(stride).enumerate() {
        let w = worker as u32;
        wave[..10].copy_from_slice(&[127, w, w << 24, 0, 0, w, 0, 0, 511, 511]);
        wave[10..19].copy_from_slice(&USERS.map(u32::from));
        wave[21..30].copy_from_slice(&[
            if w == 0 { 7 } else { 0 },
            0,
            3,
            0x1000,
            0,
            2,
            0xcafe_f00d,
            4096,
            1 - w,
        ]);
        for (&(reg, lanes), v) in rows.iter().zip(wave[32..].as_chunks_mut::<66>().0) {
            v[..2].copy_from_slice(&[lanes as u32, (lanes >> 32) as u32]);
            v[2..].fill(CANARY);
            for i in 0..3 {
                v[2 + i] = match reg {
                    0..=3 => POS[i][reg as usize].to_bits(),
                    4 => COLOR[i][0].to_bits(),
                    5 => i as u32 + 64 * w,
                    6 => COLOR[i][1].to_bits(),
                    7 => index,
                    8 | 9 => COLOR[i][reg as usize - 6].to_bits(),
                    _ => panic!("unexpected row"),
                };
            }
        }
    }
    abi
}

/// One issue, even on the two-worker run. A late invalid primitive must
/// leave every publication word untouched despite a valid scratch issue.
fn fixture(r: &StoreLinkRecord, waves: u32, fault: bool) {
    let v = &r.geometry.variants[waves as usize - 1];
    let index = 1 << 10 | (2 + u32::from(fault)) << 20;
    let abi = entry(r, waves, index);
    assert_eq!(abi.len(), v.entry.words as usize);
    let mut scratch = vec![0; 7696 + 576 * waves as usize];
    let mut output = vec![CANARY; 3343];
    scratch[2..12].copy_from_slice(&[
        1,
        waves - 1,
        1,
        0,
        3,
        0,
        1,
        0,
        if fault { 128 } else { 0 },
        1 + u32::from(fault),
    ]);
    scratch[16..18].copy_from_slice(&[1, index]);
    let issue = [1, 0x4000, 16 << 16, 4, 0x14fac, 2, 0xcafe_f00d, 4096, 1];
    scratch[7696..7705].copy_from_slice(&issue);
    output[512..515].copy_from_slice(&[0, 1, 2]);
    output[896..901].copy_from_slice(&[3, 1, 0, 0, 0]);
    output[901..910].copy_from_slice(&[2, 0, 2, 255, 0, 2, 3, 17, 0]);
    output[1934] = 1;
    output[1935..1944].copy_from_slice(&issue);
    output[1944..1946].copy_from_slice(&[0, 0]);
    for i in 0..3 {
        let [x, y, z, w] = COLOR[i];
        for (plane, base, values) in [(1, 0, POS[i]), (3, 910, COLOR[i]), (4, 1422, [y, x, z, w])] {
            let at = 16 + 640 * plane + 5 * i;
            let start = base + 4 * i;
            scratch[at] = 15;
            scratch[at + 1..at + 5].copy_from_slice(&values.map(f32::to_bits));
            output[start..start + 4].copy_from_slice(&values.map(f32::to_bits));
        }
    }
    if fault {
        output.fill(CANARY);
    }
    if let Some(dir) = std::env::var_os("RELIFT_STORELINK_FIXTURES") {
        let root = std::path::PathBuf::from(dir);
        let name = if fault { "late" } else { "joined" };
        for (ext, words) in [
            ("spv", v.compute.as_ref()),
            ("reader", r.geometry.reader.as_ref()),
            ("abi", &abi),
            ("want", &scratch),
            ("pub", &output),
        ] {
            relift_cache::write_if_changed(
                &root.join(format!("{name}{waves}.{ext}")),
                &bytes(words),
            )
            .unwrap();
        }
    }
}
