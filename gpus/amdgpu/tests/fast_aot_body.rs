use relift_gpu_amdgpu::Isa;
use relift_gpu_amdgpu::cfg::{Graph, WaveSize};
use relift_gpu_amdgpu::lower::Register::{Scalar, Vector};
use relift_gpu_amdgpu::lower::fast_aot::{Contract, Controls};
use relift_gpu_amdgpu::lower::fast_graph::OrdinaryGraph;
use relift_gpu_amdgpu::lower::fast_ready::{Verdict, analyze};
use relift_gpu_amdgpu::lower::fast_wait::prove;

const END: u32 = 0xbf810000;
const VM0: u32 = 0xbf8c3f70;
const LG0: u32 = 0xbf8cc07f;
const ONE: u32 = 0xbefe0481;
const FULL: u32 = 0xbefe04c1;
const BARRIER: u32 = 0xbf8a0000;
const ALLOC: u32 = 0xbf900009;
const PRIM: u32 = 0xf8000941;
const POS: u32 = 0xf80008cf;
const TYPED: u32 = 0xe8001000 | (22 << 19);
const DATA: u32 = 0x80010401;

fn graph(words: &[u32]) -> OrdinaryGraph<'_> {
    let decoded = Graph::decode(Isa::Ps5, words).unwrap();
    OrdinaryGraph::compare(words, &decoded).unwrap()
}

fn controls() -> Controls {
    let sh = [
        (0xc8, 0),
        (0xc9, 0),
        (0x8a, 0x002c0007),
        (0x8b, (1 << 19) | 18),
    ]
    .into();
    let ctx = [
        (0x1b1, 128),
        (0x1c3, 4),
        (0x207, 0),
        (0x1c2, 1),
        (0x2d3, 128),
        (0x2e4, 0),
    ]
    .into();
    Controls::from_tables(2, WaveSize::Wave64, &sh, &ctx).unwrap()
}

fn contract(words: &[u32]) -> Contract<'_> {
    Contract::check(graph(words), controls()).unwrap()
}

#[test]
fn typed_effects_precede_writes_and_waits() {
    let tfe = [TYPED, DATA | 1 << 23, VM0, END];
    assert_eq!(analyze(&graph(&tfe), 9), Err("effect"));
    assert_eq!(prove(&graph(&tfe)), Err("bufferControls"));
    let use4 = 0x7e140304;
    let words = [ONE, TYPED, DATA, VM0, FULL, use4, END];
    let g = graph(&words);
    let uses = analyze(&g, 9).unwrap();
    for reg in [
        Scalar(4),
        Scalar(5),
        Scalar(6),
        Scalar(7),
        Scalar(126),
        Scalar(127),
        Vector(1),
    ] {
        assert!(uses.iter().any(|a| a.word == 1 && a.register == reg));
    }
    assert!(
        uses.iter()
            .any(|a| a.word == 5 && a.register == Vector(4) && a.verdict == Verdict::Entry(!1))
    );
    prove(&g).unwrap();
    assert_eq!(prove(&graph(&[TYPED, DATA, use4, VM0, END])), Err("vmRead"));
    assert_eq!(
        prove(&graph(&[
            0xf40001c0, 0xfa000000, TYPED, DATA, VM0, LG0, END
        ])),
        Err("scalarRead")
    );
}

#[test]
fn measured_unary_keeps_the_bank_obligation() {
    let modified = [
        ONE,
        0xd8340000,
        0x00000504,
        LG0,
        BARRIER,
        0xd8d80000,
        0x06000004,
        LG0,
        (8 << 25) | (3 << 17) | (2 << 9) | 249,
        0x0606_c602,
        0x887c1110,
        ALLOC,
        PRIM,
        7,
        POS,
        0x03020100,
        END,
    ];
    let error = Contract::check(graph(&modified), controls()).unwrap_err();
    assert!(error.contains("MUL half"), "{error}");
    for op in [46, 51, 53, 54] {
        let words = [
            ONE,
            0xd8340000,
            0x00000504,
            LG0,
            BARRIER,
            0xd8d80000,
            0x06000004,
            LG0,
            0x7e000106 | op << 9,
            0x887c1110,
            ALLOC,
            PRIM,
            7,
            POS,
            0x03020100,
            END,
        ];
        let c = contract(&words);
        assert_eq!(c.open().math_table_required, op != 51);
        analyze(c.graph(), 9).unwrap();
        prove(c.graph()).unwrap();
    }
}
