use relift_gpu_amdgpu::lower::Register::{Scalar as S, Scc, Vector as V};
use relift_gpu_amdgpu::lower::{Options, Register, RegisterAccess, wave_access};
use relift_gpu_amdgpu::{Decode, Isa};

const END: u32 = 0xbf810000;

fn wave() -> Options {
    let mut options = Options::compute_wave(9, [128, 1, 1], 0, 0);
    options.wave64 = true;
    options.float_mode = 0xc0;
    options.ieee = false;
    options
}

fn check(words: &[u32], read: &[Register], write: &[Register]) {
    let program = Isa::Ps5.decode_all(words).unwrap();
    let rows = wave_access(&program, &wave()).unwrap();
    let row = rows[0].as_ref().unwrap();
    assert_eq!(
        row.read,
        read.iter().copied().collect(),
        "register read set"
    );
    assert_eq!(
        row.write,
        write.iter().copied().collect(),
        "register write set"
    );
    assert_eq!(rows[1], Some(RegisterAccess::default()));
}

#[test]
fn ordinary_wave_keeps_its_user_limit() {
    let p = Isa::Ps5.decode_all(&[END]).unwrap();
    let mut options = wave();
    options.user_sgprs = 17;
    let error = wave_access(&p, &options).unwrap_err();
    assert!(error.to_string().contains("invalid wave workgroup state"));
}

#[test]
fn scalar_and_vector_accessors() {
    check(&[0x88100c08, END], &[S(8), S(12)], &[S(16), Scc]);
    check(&[0x7e140302, END], &[V(2), S(126), S(127)], &[V(10)]);
    check(&[0xbe90047e, END], &[S(126), S(127)], &[S(16), S(17)]);
    check(&[0xbf850000, END], &[Scc], &[]);
    check(&[0xbf860000, END], &[S(106), S(107)], &[]);
    check(&[0xbf880000, END], &[S(126), S(127)], &[]);
}

#[test]
fn wave_carry_first_lane_memory_and_sdwa() {
    check(
        &[0x50140f02, END],
        &[V(2), V(7), S(106), S(107), S(126), S(127)],
        &[V(10), S(106), S(107)],
    );
    check(&[0x7e140502, END], &[V(2), S(126), S(127)], &[S(10)]);
    check(
        &[0xf4080402, 0xfa000010, END],
        &[S(4), S(5)],
        &[S(16), S(17), S(18), S(19)],
    );
    check(
        &[0x7e140cf9, 0x00050601, END],
        &[V(1), S(126), S(127)],
        &[V(10)],
    );
}

#[test]
fn no_partial_or_indexed_answers() {
    let decode = |words: &[u32]| Isa::Ps5.decode_all(words).unwrap();
    let p = decode(&[0x7e140302, 0xbf900009, END]);
    assert!(wave_access(&p, &wave()).is_err());
    let p = decode(&[0x7e148702, END]);
    assert_eq!(wave_access(&p, &wave()).unwrap()[0], None);
    let p = decode(&[0xbf820001, 0x7e140302, END]);
    let observed = wave_access(&p, &wave()).unwrap();
    assert_eq!(observed[1], None);
    assert_eq!(observed[2], Some(RegisterAccess::default()));
    assert!(wave_access(&p, &Options::known_answer_compute()).is_err());
}
