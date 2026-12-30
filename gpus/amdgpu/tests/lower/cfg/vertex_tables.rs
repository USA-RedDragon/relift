use relift_gpu_amdgpu::{
    Isa,
    cfg::{
        Graph,
        vertex_tables::{FetchError, FetchPlan, Field, trace_fetches},
    },
};
const PROGRAM: &[u32] = &[
    0x9398ff03, 0x00080008, 0x871bff03, 0x000000ff, 0x8f198c18, 0x887c1b19, 0xbf800000, 0xbf900009,
    0x819a18c0, 0x90fe1ac1, 0xf8000941, 0x00000000, 0x819d1bc0, 0x90fe1dc1, 0x7e1e02f2, 0xf4040405,
    0xfa000000, 0xf4000485, 0xfa000008, 0xbe8a03ff, 0x06880fac, 0xbe8b03ff, 0x0b210927, 0xbf8cc07f,
    0x8f188410, 0x8718ff18, 0x000001f0, 0xf4080104, 0x30000000, 0x9399ff10, 0x0001001a, 0xbf068019,
    0xbf800000, 0x859a807e, 0xd5010000, 0x006a0b08, 0x9399ff10, 0x00020005, 0x9899ff19, 0x000c0000,
    0x949c190a, 0x9399ff10, 0x00070007, 0x8f1e8c19, 0xbf8cc07f, 0x871fff07, 0xfff80000, 0x881e1f1e,
    0x881e1c1e, 0xbf068019, 0x85071e07, 0x8f188412, 0x8718ff18, 0x000001f0, 0xf4080504, 0x30000000,
    0x8f188411, 0x8718ff18, 0x000001f0, 0xf4080004, 0x30000000, 0x939aff10, 0x000c000e, 0xe0082000,
    0x1a010a00, 0x9399ff12, 0x0001001a, 0xbf068019, 0xbf800000, 0x859a807e, 0xd5010000, 0x006a0b08,
    0x9399ff12, 0x00020005, 0x9899ff19, 0x000c0000, 0x949c190a, 0x9399ff12, 0x00070007, 0x8f1e8c19,
    0xbf8cc07f, 0x871fff17, 0xfff80000, 0x881e1f1e, 0x881e1c1e, 0xbf068019, 0x85171e17, 0x939aff12,
    0x000c000e, 0xe0042000, 0x1a050d00, 0x9399ff11, 0x0001001a, 0xbf068019, 0xbf800000, 0x859a807e,
    0xd5010000, 0x006a0b08, 0x9399ff11, 0x00020005, 0x9899ff19, 0x000c0000, 0x949c190a, 0x9399ff11,
    0x00070007, 0x8f1e8c19, 0xbf8cc07f, 0x871fff03, 0xfff80000, 0x881e1f1e, 0x881e1c1e, 0xbf068019,
    0x85031e03, 0x939aff11, 0x000c000e, 0xe00c2000, 0x1a001000, 0xbf8c3f70, 0xf80008cf, 0x0f0c0b0a,
    0xf800020f, 0x13121110, 0xf8000213, 0xffff0e0d, 0xbf810000,
];
fn proof(p: &[u32]) -> Result<Option<FetchPlan>, FetchError> {
    trace_fetches(&Graph::decode(Isa::Ps5, p).unwrap(), 8, 4)
}
#[test]
fn retained_moves_need_a_live_export_and_an_entry_source() {
    let mut words = PROGRAM.to_vec();
    let mov = words.remove(14);
    words.insert(23, mov);
    for src in [128, 193, 242, 261, 264] {
        words[23] = (mov & !511) | src;
        let plan = proof(&words).expect("retained move").unwrap();
        let graph = Graph::decode(Isa::Ps5, &words).unwrap();
        let at = graph
            .nodes
            .iter()
            .position(|n| n.inst.name() == "V_MOV_B32")
            .unwrap();
        assert!(!plan.remove.contains(&at));
    }
    for src in [0, 106, 126, 256, 262] {
        words[23] = (mov & !511) | src;
        assert!(proof(&words).is_err());
    }
    words[23] = mov ^ (1 << 17);
    assert!(proof(&words).is_err());
}

#[test]
fn prove_interleaved_fetches_from_their_reaching_words() {
    let plan = proof(PROGRAM).unwrap().unwrap();
    assert_eq!(plan.reads.len(), 5);
    assert_eq!(plan.fetches.len(), 3);
    assert!(plan.remove.windows(2).all(|w| w[0] < w[1]));
    assert!(plan.reads.windows(2).all(|w| w[0].at < w[1].at));
    assert_eq!(
        plan.reads
            .iter()
            .map(|r| (r.root, r.offset, r.words))
            .collect::<Vec<_>>(),
        [(10, 0, 2), (10, 8, 1), (8, 0, 4), (8, 0, 4), (8, 0, 4)]
    );
    for (n, (read, word)) in [(0, 0), (1, 0), (0, 1)].into_iter().enumerate() {
        let f = plan.fetches[n];
        let r = plan.reads[n + 2];
        let field = |shift, mask, scale| Field {
            read,
            word,
            shift,
            mask,
            scale,
            bias: 0,
        };
        assert_eq!(r.dynamic, Some(field(0, 31, 16)));
        assert_eq!((f.descriptor_read, f.descriptor_word), (n + 2, 0));
        assert_eq!(f.index, field(26, 1, 1));
        assert_eq!((f.equal, f.if_true, f.if_false), (0, 5, 8));
        assert_eq!(f.soffset, Some(field(14, 4095, 1)));
        let rep = f.replacement.unwrap();
        assert_eq!((rep.word, rep.keep, rep.shift), (3, 0xfff80000, 12));
        assert_eq!(rep.format, field(7, 127, 1));
        assert_eq!(rep.key, field(5, 3, 1));
        assert_eq!(rep.entries, [0xfac, 0x688, 0x927, 0xb21]);
        assert!(plan.remove.contains(&r.at));
        assert!(!plan.remove.contains(&f.at));
        assert!(r.at < f.at);
    }
    assert!(plan.reads[4].at < plan.fetches[0].at);
    let mut p = PROGRAM.to_vec();
    p[61] = 0x9390ff10;
    p[64] = 0x10010a00;
    assert_eq!(
        proof(&p).unwrap().unwrap().fetches[0].soffset,
        plan.fetches[0].soffset
    );
    assert!(proof(&[0xbf810000]).unwrap().is_none());
}
#[test]
fn reject_unproved_inputs_and_non_private_definitions() {
    for (at, op) in [
        (15, 0xf4040404),
        (21, 0xbe8c03ff),
        (26, 0x1f1),
        (31, 0xbf068119),
        (33, 0x859a8008),
        (35, 0x006a0a08),
        (39, 0xd0000),
        (46, 0xfff00000),
        (62, 0xd000e),
        (64, 0x1a020a00),
        (119, 0x0f0c0b00),
    ] {
        let mut p = PROGRAM.to_vec();
        p[at] = op;
        assert!(proof(&p).is_err(), "{at}");
    }
    for (at, op) in [
        (15, 0xbe890301),
        (15, 0x7e0a0302),
        (15, 0x7e100302),
        (33, 0xbf060c08),
        (34, 0xbe9b0308),
        (34, 0x90fe0cc1),
        (63, 0xbe850308),
        (63, 0xbe870308),
        (63, 0xbe9a0308),
        (63, 0xbe90036a),
        (63, 0xbe90037e),
        (63, 0x85118080),
        (63, 0xbefe0408),
    ] {
        let mut p = PROGRAM.to_vec();
        p.insert(at, op);
        assert!(proof(&p).is_err(), "{at} {op:x}");
    }
    let mut p = PROGRAM.to_vec();
    p[15..29].rotate_right(2);
    assert!(proof(&p).is_err());
    let mut p = PROGRAM.to_vec();
    p.insert(27, 0x80181018);
    assert!(proof(&p).is_err());
    let g = Graph::decode(Isa::Ps5, PROGRAM).unwrap();
    assert!(trace_fetches(&g, 8, 3).is_err());
}
#[test]
fn mask_pair_must_reach_both_words_including_vcc() {
    for pair in [26u32, 106] {
        let mut p = PROGRAM.to_vec();
        p[33] = 0x8580807e | (pair << 16);
        p[35] = (pair << 18) | (261 << 9) | 264;
        assert!(proof(&p).unwrap().is_some());
        for half in 0..2 {
            let mut q = p.clone();
            q.insert(34, 0xbe800308 | ((pair + half) << 16));
            assert_eq!(proof(&q), Err(FetchError::Mask));
        }
    }
    let mut unknown = PROGRAM.to_vec();
    unknown.insert(34, 0xbe9a0608);
    assert_eq!(proof(&unknown), Err(FetchError::Mask));
    let mut ambiguous = PROGRAM.to_vec();
    ambiguous.splice(34..34, [0xbf840001, 0xbe9a0308]);
    assert_eq!(proof(&ambiguous), Err(FetchError::Control));
}
#[test]
fn export_keeps_scc_and_select_replaces_only_one_vector_word() {
    use relift_gpu_amdgpu::cfg::{
        Definition::Write,
        Definitions,
        Slot::{Scc, Vector},
    };
    let g = Graph::decode(
        Isa::Ps5,
        &[
            0xbf060c08,
            0xf800000f,
            0x04030701,
            0xe0042000,
            0x80040a00,
            0xd501000b,
            (261 << 9) | 264,
            0xbf810000,
        ],
    )
    .unwrap();
    let d = Definitions::analyze(&g).unwrap();
    assert_eq!(d.before(2, Scc), Write { node: 0, word: 0 });
    assert_eq!(d.before(4, Vector(10)), Write { node: 2, word: 0 });
    assert_eq!(d.before(4, Vector(11)), Write { node: 3, word: 0 });
}
