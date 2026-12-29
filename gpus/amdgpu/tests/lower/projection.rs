use relift_gpu_amdgpu::lower::vertex_lane_local;
use relift_gpu_amdgpu::{Decode, Isa};

fn local(words: &[u32], wave64: bool) -> bool {
    vertex_lane_local(&Isa::Ps5.decode_all(words).unwrap(), wave64)
}

#[test]
fn scalar_observation_requires_the_whole_wave() {
    let p = [0xbf06877e, 0xbf840001, 0x7e000281, 0xbf810000];
    assert!(!local(&p, false));
}

const END: u32 = 0xbf810000;
const CMP: u32 = 0x7d840080;
const SELECT: u32 = 0x02040280;
const SAVE: u32 = 0xbe903c6a;
const SAVE64: u32 = 0xbe90246a;

#[test]
fn compare_carry_select_and_exports_are_local() {
    for wide in [false, true] {
        assert!(local(
            &[
                0x7e0202ff,
                3f32.to_bits(),
                CMP,
                SELECT,
                0xf80008cf,
                0x01010202,
                0xf800020f,
                0x02020202,
                0xf800021f,
                0x01010101,
                END
            ],
            wide
        ));
        assert!(local(&[CMP, 0x50140f02, SELECT, END], wide));
        assert!(local(&[0x7da40080, 0x7e000281, END], wide));
        assert!(local(
            &[0xd4c20006, 0x00000902, 0xd501000a, 0x00180902, END],
            wide
        ));
    }
}

#[test]
fn masked_exec_can_be_saved_and_restored_but_not_observed() {
    for (wide, save, restore) in [(false, SAVE, 0xbefe0310), (true, SAVE64, 0xbefe0410)] {
        assert!(local(&[CMP, save, SELECT, restore, END], wide));
        assert!(!local(&[CMP, save, 0x7e020210, END], wide));
        assert!(!local(&[CMP, save, 0xbf840001, restore, END], wide));
        assert!(!local(
            &[CMP, save, 0xbf880001, 0xbe820381, restore, 0x7e000202, END],
            wide
        ));
        assert!(!local(&[CMP, 0xbf860001, SELECT, END], wide));
        for source in [251, 252, 253] {
            assert!(!local(&[CMP, save, 0x7e000200 | source, END], wide));
        }
    }
}

#[test]
fn boolean_masks_require_splats_and_matching_halves() {
    assert!(local(&[CMP, 0x877ec16a, END], false));
    assert!(local(&[CMP, 0x87fec16a, END], true));
    assert!(!local(&[CMP, 0x877e816a, END], false));
    assert!(!local(&[CMP, 0x877ec16a, END], true));
    assert!(!local(&[CMP, SAVE64, 0xbe910380, 0xbefe0410, END], true));
    assert!(!local(&[CMP, SAVE64, 0xbefe0411, END], true));
    assert!(!local(&[CMP, SAVE64, 0x7e020211, END], true));
    assert!(!local(&[0xd4c20004, 0x00000902, END], true));
}

#[test]
fn revisit_loop_headers_and_merge_both_conditional_paths() {
    let read = 0x7e020210;
    let cmp_s = 0xbf068700;
    assert!(local(&[read, 0xbe900381, cmp_s, 0xbf84fffc, END], false));
    assert!(!local(&[read, 0xbe90037e, cmp_s, 0xbf84fffc, END], false));
    assert!(!local(&[cmp_s, 0xbf840001, 0xbe90037e, read, END], false));
    assert!(local(
        &[cmp_s, 0xbf840001, 0xbe90037e, 0xbe900381, read, END],
        false
    ));
    assert!(!local(&[0xbf820001, 0x7e0202ff, 0, END], false));
    assert!(!local(&[0xbf820001, END], false));
    assert!(local(&[0xbf820001, 0x7e140502, END], false));
}

#[test]
fn reject_lane_operations_and_mask_addresses() {
    for op in [0x7e140502, 0xbe90097e, 0xbe900f7e] {
        assert!(!local(&[op, END], false));
    }
    assert!(!local(&[0xd765000a, 0x00000902, END], false));
    assert!(local(&[0xf4000402, 0xfa000010, END], false));
    assert!(!local(&[0xbe84037e, 0xf4000402, 0xfa000010, END], false));
}
fn curve(words: &[u32]) -> bool {
    let p = Isa::Ps5.decode_all(words).unwrap();
    relift_gpu_amdgpu::lower::pixel_curve_lane_local(&p)
}

const POWER: [u32; 13] = [
    0xbeea047e, 0x7c380ef9, 0x06060001, 0xbf880008, 0x7e144f02, 0xbe8c03ff, 0x3f800000, 0x101414ff,
    0x40000000, 0x7e144b0a, 0x4202140c, 0x3f000000, 0xbefe046a,
];

#[test]
fn curve_control_is_lane_local_only_with_a_private_scalar() {
    let mut words = POWER.to_vec();
    words.push(END);
    let decoded = Isa::Ps5.decode_all(&words).unwrap();
    assert_eq!(decoded[5].name(), "V_MUL_F32");
    assert_eq!(decoded[5].words(), 2);
    assert!(
        curve(&words),
        "{:?}",
        decoded
            .iter()
            .map(|i| (i.name(), i.encoding().name))
            .collect::<Vec<_>>()
    );
    let mut triple = POWER.to_vec();
    triple.extend_from_slice(&POWER[1..]);
    triple.extend_from_slice(&POWER[1..]);
    triple.extend([0x5e001502, 0xf8001c0f, 0xffff0100, END]);
    assert!(curve(&triple));
    for (i, w) in [
        (3, 0xbf880007),
        (3, 0xbf880009),
        (5, 0xbeea03ff),
        (5, 0xbefe03ff),
        (10, 0x4202140d),
        (12, 0xbefe040c),
        (2, 0x06060001 | (1 << 20)),
        (4, 0x7e144e6a),
    ] {
        let mut bad = words.clone();
        bad[i] = w;
        assert!(!curve(&bad), "mutation {i}");
    }
    words.insert(13, 0x10040e0c);
    assert!(!curve(&words));
}
