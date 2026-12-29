use super::{COND, END, Graph, Isa, JUMP};
use relift_gpu_amdgpu::cfg::compute::{
    Descriptor, Origins, Refusal, Special,
    Word::{Constant, Read, User},
};
const LOAD: u32 = 0xf40c0402;
const WAIT: u32 = 0xbf8cc07f;
const BUFFER: u32 = 0xe0300010;
const ARG: u32 = 0x80020a00;
fn trace(words: &[u32], users: u32) -> Result<Descriptor, Refusal> {
    let g = Graph::decode(Isa::Ps5, words).unwrap();
    let proof = Origins::analyze(&g, users)?;
    proof.descriptor(
        g.nodes
            .iter()
            .position(|n| {
                n.inst.field("SRSRC").is_some() || n.inst.name().starts_with("S_BUFFER_LOAD")
            })
            .unwrap(),
    )
}
#[test]
fn assembled_user_pair_retains_independent_descriptor_metadata() {
    for (op, arg) in [(BUFFER, ARG), (0xe8080010, ARG), (0xf4200404, 0xfa000010)] {
        let p = [0xbe880400, 0xbe8a03ff, 0x12345678, 0xbe8b0381, op, arg, END];
        assert_eq!(
            trace(&p, 2).unwrap().words,
            [User(0), User(1), Constant(0x12345678), Constant(1)]
        );
    }
    let p = [
        JUMP | 3,
        BUFFER,
        ARG,
        END,
        0xbe880400,
        0xbe8a0402,
        JUMP | 0xfffa,
    ];
    assert_eq!(
        trace(&p, 4).unwrap().words,
        [User(0), User(1), User(2), User(3)]
    );
}
#[test]
fn acyclic_paths_require_one_origin_and_completion_before_any_use() {
    let p = [
        0xbe840400,
        LOAD,
        0xfa000010,
        0xbe840402,
        COND | 2,
        WAIT,
        JUMP | 1,
        WAIT,
        0xbe880414,
        0xbe8a0416,
        BUFFER,
        ARG,
        END,
    ];
    assert_eq!(
        trace(&p, 4).unwrap().words,
        std::array::from_fn(|i| Read {
            site: 1,
            pair: 0,
            offset: 16,
            words: 8,
            word: 4 + i as u8
        })
    );
    for k in [5, 7] {
        let mut q = p;
        q[k] = 0xbf800000;
        assert_eq!(trace(&q, 4), Err(Refusal::MissingWait));
    }
    assert_eq!(
        trace(
            &[
                LOAD, 0xfa000010, 0xbe880410, WAIT, 0xbe8a0412, BUFFER, ARG, END
            ],
            6
        ),
        Err(Refusal::MissingWait)
    );
    assert_eq!(
        trace(&[COND | 1, 0xbe880300, BUFFER, ARG, END], 12),
        Err(Refusal::Ambiguous)
    );
    assert_eq!(
        trace(&[0xbe880508, BUFFER, ARG, END], 12),
        Err(Refusal::Unknown)
    );
}
#[test]
fn refuse_unbound_split_dynamic_and_unsupported_origins() {
    for (p, reason) in [
        (vec![], Refusal::Unbound),
        (vec![0xbe880300, 0xbe890302], Refusal::SplitPair),
        (vec![0x87080100], Refusal::Producer("S_AND_B32")),
        (vec![LOAD, 0x04000010, WAIT, 0xbe880410], Refusal::Dynamic),
        (
            vec![0xbe850302, LOAD, 0xfa000010, WAIT, 0xbe880410],
            Refusal::SplitPair,
        ),
        (
            vec![LOAD, 0xfa000010, WAIT, 0xf4080208, 0xfa000000, WAIT],
            Refusal::Indirect,
        ),
        (
            vec![
                LOAD, 0xfa000010, WAIT, 0xbe880410, LOAD, 0xfa000010, WAIT, 0xbe8a0412,
            ],
            Refusal::MultipleReads,
        ),
        (vec![COND | 0xffff], Refusal::Control),
    ] {
        let mut q = p;
        q.extend([BUFFER, ARG, END]);
        assert_eq!(trace(&q, 6), Err(reason));
    }
}
#[test]
fn no_special_launch_register_is_a_user_pointer() {
    for (src, kind) in [
        (106, Special::Vcc),
        (107, Special::Vcc),
        (108, Special::Trap),
        (124, Special::M0),
        (126, Special::Exec),
        (127, Special::Exec),
        (253, Special::Scc),
    ] {
        assert_eq!(
            trace(&[0xbe880300 | src, BUFFER, ARG, END], 12),
            Err(Refusal::Special(kind))
        );
    }
    assert_eq!(
        trace(&[0xbe8b037d, BUFFER, ARG, END], 12).unwrap().words[3],
        Constant(0)
    );
    assert_eq!(
        trace(&[0xbe88037d, BUFFER, ARG, END], 12),
        Err(Refusal::SplitPair)
    );
    assert_eq!(
        trace(&[BUFFER, 0x801a0a00, END], 16),
        Err(Refusal::Special(Special::Vcc))
    );
}
#[test]
fn classify_invalid_query_and_non_integer_sources() {
    let g = Graph::decode(Isa::Ps5, &[END]).unwrap();
    let proof = Origins::analyze(&g, 0).unwrap();
    assert_eq!(proof.descriptor(0), Err(Refusal::Consumer("S_ENDPGM")));
    assert_eq!(proof.descriptor(1), Err(Refusal::BadUse));
    assert!(matches!(Origins::analyze(&g, 17), Err(Refusal::Users)));
    assert_eq!(
        trace(&[0xbe8a03f2, BUFFER, ARG, END], 12),
        Err(Refusal::ConstantForm)
    );
    assert_eq!(
        trace(&[0xbe8a03eb, BUFFER, ARG, END], 12),
        Err(Refusal::Special(Special::Other))
    );
    assert_eq!(
        trace(&[LOAD, 0xfa000003, WAIT, 0xbe880410, BUFFER, ARG, END], 12),
        Err(Refusal::Alignment)
    );
    assert_eq!(
        trace(
            &[
                LOAD, 0xfa000010, WAIT, 0xbe880310, LOAD, 0xfa000010, WAIT, 0xbe890311, BUFFER,
                ARG, END
            ],
            12
        ),
        Err(Refusal::SplitPair)
    );
}
