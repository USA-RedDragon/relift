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
fn vector_only_effects_keep_a_waited_scalar_origin_at_a_join() {
    let load = [LOAD, 0xfa000010, WAIT, 0xbe880410, 0xbe8a0412];
    let image = [0xf0000308, 0x00020a14];
    let program = [
        &load[..],
        &[COND | 2, 0x20080901, JUMP | 2],
        &image,
        &[BUFFER, ARG, END],
    ]
    .concat();
    let query = |words: &[u32]| {
        let graph = Graph::decode(Isa::Ps5, words).unwrap();
        let at = graph
            .nodes
            .iter()
            .position(|n| n.inst.name() == "BUFFER_LOAD_DWORD")
            .unwrap();
        Origins::analyze(&graph, 6)?.descriptor(at)
    };
    assert_eq!(
        query(&program).unwrap().words,
        std::array::from_fn(|word| Read {
            site: 0,
            pair: 4,
            offset: 16,
            words: 8,
            word: word as u8,
        })
    );
    let mut overwrite = program.clone();
    overwrite[6] = 0xbe880380;
    assert_eq!(query(&overwrite), Err(Refusal::Ambiguous));
    let mut sequential = load.to_vec();
    sequential.extend([0xbe880380, BUFFER, ARG, END]);
    assert_eq!(query(&sequential), Err(Refusal::SplitPair));
    let mut different = load.to_vec();
    different.extend([
        COND | 5,
        LOAD,
        0xfa000020,
        WAIT,
        0xbe880410,
        0xbe8a0412,
        BUFFER,
        ARG,
        END,
    ]);
    assert_eq!(query(&different), Err(Refusal::Ambiguous));
}

#[test]
fn image_descriptor_requires_the_same_eight_waited_words_at_a_join() {
    let image = [0xf0000308, 0x00040a14];
    let mut p = vec![LOAD, 0xfa000020, WAIT, COND | 2, 0x20080901, JUMP | 2];
    p.extend(image);
    p.extend(image);
    p.push(END);
    let query = |words: &[u32]| {
        let g = Graph::decode(Isa::Ps5, words).unwrap();
        let at = g
            .nodes
            .iter()
            .rposition(|n| n.inst.name() == "IMAGE_LOAD")
            .unwrap();
        Origins::analyze(&g, 6)?.image_descriptor(at)
    };
    let origin = query(&p).unwrap();
    assert_eq!(
        (
            origin.user_pair,
            origin.load_offset,
            origin.load_words,
            origin.first_word
        ),
        (4, 32, 8, 0)
    );
    let mut missing = p.clone();
    missing[2] = 0xbf800000;
    assert_eq!(query(&missing), Err(Refusal::MissingWait));
    let mut reg_write = p.clone();
    reg_write[4] = 0x7e200502;
    assert_eq!(query(&reg_write), Err(Refusal::Ambiguous));
    let mut partial = vec![LOAD, 0xfa000020, WAIT, 0xbe910380];
    partial.extend(image);
    partial.push(END);
    assert_eq!(query(&partial), Err(Refusal::SplitPair));
    let mut other = vec![LOAD, 0xfa000020, WAIT, COND | 3, LOAD, 0xfa000040, WAIT];
    other.extend(image);
    other.push(END);
    assert_eq!(query(&other), Err(Refusal::Ambiguous));
}

#[test]
fn image_descriptor_refuses_pending_overlapping_scalar_loads() {
    let image = [0xf0000308, 0x00040a14];
    let query = |prefix: &[u32]| {
        let program = [prefix, &image, &[END]].concat();
        let g = Graph::decode(Isa::Ps5, &program).unwrap();
        let at = g
            .nodes
            .iter()
            .position(|n| n.inst.name() == "IMAGE_LOAD")
            .unwrap();
        Origins::analyze(&g, 6).unwrap().image_descriptor(at)
    };
    for earlier in [LOAD, 0xf4080502] {
        assert_eq!(
            query(&[earlier, 0xfa000020, LOAD, 0xfa000040, WAIT]),
            Err(Refusal::PendingOverlap)
        );
        assert_eq!(
            query(&[earlier, 0xfa000020, WAIT, LOAD, 0xfa000040, WAIT])
                .unwrap()
                .load_offset,
            64
        );
    }
    assert!(query(&[0xf40c0602, 0xfa000020, LOAD, 0xfa000040, WAIT]).is_ok());
    let g = Graph::decode(
        Isa::Ps5,
        &[0xf40c0102, 0xfa000020, WAIT, image[0], 0x00010a14, END],
    )
    .unwrap();
    assert_eq!(
        Origins::analyze(&g, 6).unwrap().image_descriptor(2),
        Err(Refusal::PendingOverlap)
    );
}

#[test]
fn image_binding_records_keep_load_and_store_shapes_distinct() {
    use relift_gpu_amdgpu::cfg::compute::{ImageAccess, ImageBindingError};
    let p = [
        LOAD, 0xfa000020, WAIT, 0xf0000308, 0x00040a14, 0xf0000308, 0x00040c18, LOAD, 0xfa000040,
        WAIT, 0xf0200f10, 0x00040e1c, END,
    ];
    let bindings = |code: &[u32]| {
        let graph = Graph::decode(Isa::Ps5, code).unwrap();
        Origins::analyze(&graph, 6).unwrap().image_bindings()
    };
    let plan = bindings(&p).unwrap();
    assert_eq!(plan.bindings.len(), 2);
    assert_eq!(
        plan.uses.iter().map(|u| u.binding).collect::<Vec<_>>(),
        [0, 0, 1]
    );
    assert!(plan.uses.iter().all(|u| !u.unorm));
    let mut unorm = p;
    unorm[3] |= 1 << 12;
    let unorm = bindings(&unorm).unwrap();
    assert!(unorm.uses[0].unorm);
    assert!(!unorm.uses[1].unorm);
    assert_eq!(plan.bindings[0].access, ImageAccess::Read2d);
    assert_eq!(plan.bindings[1].access, ImageAccess::Write3d);
    assert_eq!(plan.bindings[1].descriptor.load_offset, 64);
    for (mask, why) in [
        (1 << 7, "DLC"),
        (1 << 14, "DA"),
        (4 << 8, "DMASK"),
        (8, "DIM"),
    ] {
        let mut changed = p;
        changed[3] ^= mask;
        assert_eq!(bindings(&changed), Err(ImageBindingError::Field(why)));
    }
    let mut alias = p;
    alias[8] = 0xfa000020;
    assert_eq!(bindings(&alias), Err(ImageBindingError::Alias));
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
