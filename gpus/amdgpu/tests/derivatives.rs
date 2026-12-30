use relift_gpu_amdgpu::{
    Isa,
    cfg::{Graph, WaveSize, progress},
    lower::prove_pixel_derivatives,
};
use std::collections::BTreeSet;

const SAMPLE: [u32; 2] = [0xf0800f09, 0x00400800];
const WAIT: u32 = 0xbf8c3f70;
const STOP: &str = "divergent derivative";

fn counted(body: &[u32]) -> Graph {
    let mut words = vec![0xbe900383];
    words.extend_from_slice(body);
    let back = -(body.len() as i16 + 3);
    words.extend([
        0x80908110,
        0xbf078010,
        0xbf850000 | u32::from(back as u16),
        0xbf810000,
    ]);
    Graph::decode(Isa::Ps5, &words).unwrap()
}

fn check(g: &Graph, inputs: u32) -> Result<BTreeSet<usize>, &'static str> {
    prove_pixel_derivatives(g, WaveSize::Wave32, 12, inputs)
}

#[test]
fn implicit_lod_survives_uniform_iterations_with_updated_coordinates() {
    let g = counted(&[SAMPLE[0], SAMPLE[1], WAIT, 0x7e000308]);
    assert_eq!(
        progress::prove(&g, WaveSize::Wave32).unwrap()[&1],
        progress::Bound::Constant(3)
    );
    assert_eq!(check(&g, 2), Ok(BTreeSet::from([1])));
    assert_eq!(check(&g, 1), Err(STOP));
    assert_eq!(
        prove_pixel_derivatives(&g, WaveSize::Wave32, 11, 2),
        Err(STOP)
    );
}

#[test]
fn every_coordinate_and_site_requires_helpers_even_on_a_join() {
    let g = counted(&[
        0xbf008000, 0xbf850001, 0x7e040301, SAMPLE[0], SAMPLE[1], WAIT, 0xf0800f0b, SAMPLE[1], 2,
        WAIT,
    ]);
    assert_eq!(check(&g, 3), Ok(BTreeSet::from([4, 6])));
    assert_eq!(check(&g, 2), Err(STOP));
}

#[test]
fn bias_and_array_layers_are_live_inputs() {
    for word in [0xf0940f09, 0xf0800f29] {
        let g = counted(&[word, SAMPLE[1], WAIT]);
        assert_eq!(check(&g, 3), Ok(BTreeSet::from([1])));
        assert_eq!(check(&g, 2), Err(STOP));
    }
}

#[test]
fn invariant_coordinates_do_not_license_implicit_lod_on_a_varying_latch() {
    let words = [
        SAMPLE[0], SAMPLE[1], WAIT, 0x7d840300, 0xbf87fffb, 0xbf810000,
    ];
    let g = Graph::decode(Isa::Ps5, &words).unwrap();
    assert_eq!(check(&g, 2), Err(STOP));
}

#[test]
fn masked_coordinates_votes_and_projected_descriptors_are_not_uniform() {
    for prefix in [
        0x7da4040a, 0x7e000502, 0xbefe0380, 0xbf870003, 0xbf880003, 0xbf850003,
    ] {
        let g = counted(&[prefix, SAMPLE[0], SAMPLE[1], WAIT]);
        assert_eq!(check(&g, 16), Err(STOP), "{prefix:x}");
    }
}

#[test]
fn loop_carried_descriptor_mask_invalidates_an_earlier_sample() {
    let g = counted(&[SAMPLE[0], SAMPLE[1], WAIT, 0x7d840300, 0xbe80036a]);
    assert_eq!(check(&g, 2), Err(STOP));
}
