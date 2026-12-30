use super::{State, Value};
use relift_gpu_amdgpu::{Decode, Isa};

#[test]
fn fma_mix_tracks_each_half_and_pending_overwrites() {
    let mut state = State {
        values: [Value::Undefined; 256],
        primitive: false,
        uniform_scc: false,
        scalars: 0,
        exported: false,
    };
    let code = |dst: u32, sel: u32| {
        Isa::Ps5
            .decode_all(&[
                0xcc20_0000 | dst | sel << 11,
                258 | 259 << 9 | 260 << 18 | 3 << 27 | 2 << 29,
            ])
            .unwrap()[0]
    };
    state.values[2] = Value::PartialHalf(1);
    state.values[3] = Value::PartialHalf(2);
    state.values[4] = Value::Ready;
    for sel in [0, 1, 3] {
        assert!(
            state
                .mix(&code(2, sel))
                .unwrap_err()
                .contains("missing half")
        );
    }
    for bad in [
        Value::PartialHalf(1),
        Value::PartialHalf(2),
        Value::Pending,
        Value::Undefined,
        Value::FirstHalf(0),
    ] {
        state.values[4] = bad;
        assert!(state.mix(&code(2, 2)).is_err());
    }
    state.values[4] = Value::Ready;
    state.values[5] = Value::Pending;
    assert!(
        state
            .mix(&code(5, 2))
            .unwrap_err()
            .contains("pending overwrite")
    );
    assert!(state.require(2).is_err());
    state.mix(&code(2, 2)).unwrap();
    assert!(state.require(2).is_ok());
    assert!(state.require(3).is_err());
}
