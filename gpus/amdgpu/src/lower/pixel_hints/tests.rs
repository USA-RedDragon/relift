use super::*;
use crate::Isa;

fn plan(words: &[u32], users: u32) -> Result<Vec<Hint>, &'static str> {
    let graph = Graph::decode(Isa::Ps5, words).unwrap();
    analyze(&graph, users)?
        .into_iter()
        .map(|row| row.hint)
        .collect()
}

const WAIT: u32 = 0xbf8c_0000;
const END: u32 = 0xbf81_0000;
const ROOT: u32 = 0xf408_0300;
const NULL_OFF: u32 = 0xfa00_0000;

#[test]
fn exact_chain() {
    let code = [
        ROOT,
        NULL_OFF | 16,
        WAIT,
        0xf420_0406,
        NULL_OFF | 4,
        WAIT,
        END,
    ];
    let plan = plan(&code, 2).unwrap();
    assert_eq!(plan.len(), 2);
    assert_eq!(plan[0].bytes, 16, "PIX1 exact root extent");
    assert_eq!(plan[0].offset, 16);
    assert_eq!(plan[0].site, 1);
    assert_eq!(plan[0].root, Root::User(0));
    assert_eq!(plan[1].site, 2);
    assert_eq!(plan[1].root, Root::Read { site: 1, word: 0 });
    assert_eq!(plan[1].kind, Kind::Buffer);
    assert_eq!(plan[1].bytes, 4);
    assert_eq!(plan[1].offset, 4);
}

#[test]
fn scalar_family() {
    for (op, bytes) in [(0u32, 4), (1, 8), (2, 16), (3, 32), (4, 64)] {
        let code = [0xf400_0400 | (op << 18), NULL_OFF | 12, WAIT, END];
        let got = plan(&code, 2).unwrap();
        assert_eq!(got[0].kind, Kind::Pair);
        assert_eq!(got[0].root, Root::User(0));
        assert_eq!((got[0].offset, got[0].bytes), (12, bytes));
        let code = [
            ROOT,
            NULL_OFF,
            WAIT,
            0xf420_0406 | (op << 18),
            NULL_OFF | 12,
            WAIT,
            END,
        ];
        let got = plan(&code, 2).unwrap();
        assert_eq!(got[1].kind, Kind::Buffer);
        assert_eq!((got[1].offset, got[1].bytes), (12, bytes));
    }
}

#[test]
fn subspan_and_overwrite() {
    let code = [ROOT, NULL_OFF, WAIT, 0xf404_0387, NULL_OFF, WAIT, END];
    let got = plan(&code, 2).unwrap();
    assert_eq!(got[1].root, Root::Read { site: 1, word: 2 });
    assert_eq!(got[1].kind, Kind::Pair);
    let deep = [
        ROOT,
        NULL_OFF,
        WAIT,
        0xf404_0387,
        NULL_OFF,
        WAIT,
        0xf400_0407,
        NULL_OFF,
        WAIT,
        END,
    ];
    assert_eq!(plan(&deep, 2), Err("PIX1 hint chain depth"));
}

#[test]
fn mixed_or_divergent_words() {
    let mut code = vec![
        ROOT,
        NULL_OFF,
        WAIT,
        0xbe8d_0380,
        0xf400_0406,
        NULL_OFF,
        WAIT,
        END,
    ];
    assert_eq!(plan(&code, 2), Err("PIX1 hint root"));
    code.splice(3..3, [0xbf06_8081, 0xbf84_0001]);
    assert_eq!(plan(&code, 2), Err("PIX1 hint root"));
}

#[test]
fn offset_limits() {
    let masked = [0x8704_8c02, ROOT, 4 << 25, WAIT, END];
    assert_eq!(plan(&masked, 3), Err("PIX1 hint bounded offset"));
    assert_eq!(
        plan(&[ROOT, 2 << 25, WAIT, END], 3),
        Err("PIX1 hint dynamic offset")
    );
    assert_eq!(
        plan(&[ROOT, NULL_OFF | 2, WAIT, END], 2),
        Err("PIX1 hint controls")
    );
}

#[test]
fn no_default_extent() {
    for x in [0xe000_0000, 0xe034_0000] {
        assert_eq!(
            plan(&[x, 0x8000_0400, WAIT, END], 4),
            Err("PIX1 hint extent")
        );
    }
}

#[test]
fn image_ordinal_is_not_a_byte_hint() {
    let code = [
        0x7e00_0280,
        0x7e02_0280,
        0xf000_0f08,
        0x0002_0400,
        WAIT,
        ROOT,
        NULL_OFF,
        WAIT,
        END,
    ];
    let got = plan(&code, 16).unwrap();
    assert_eq!(got.len(), 1);
    assert_eq!(got[0].site, 2);
}

#[test]
fn loop_header_forgets_entry() {
    let code = [ROOT, NULL_OFF, WAIT, 0xbf06_8081, 0xbf85_fffb, END];
    assert_eq!(plan(&code, 2), Err("PIX1 hint root"));
}

#[test]
fn moved_pair_and_exact_constant() {
    let code = [
        0xbe84_0400,
        0xbe86_0384,
        ROOT | 2,
        (6 << 25) | 12,
        WAIT,
        END,
    ];
    let got = plan(&code, 2).unwrap();
    assert_eq!(got[0].root, Root::User(0));
    assert_eq!(got[0].offset, 16);
}

#[test]
fn unmeasured_user_descriptor() {
    assert_eq!(
        plan(&[0xf420_0400, NULL_OFF, WAIT, END], 4),
        Err("PIX1 hint user descriptor")
    );
}

#[test]
fn bad_input_and_refused_parent() {
    let code = [ROOT, 2 << 25, WAIT, 0xf420_0406, NULL_OFF, WAIT, END];
    let graph = Graph::decode(Isa::Ps5, &code).unwrap();
    assert_eq!(analyze(&graph, 33), Err("PIX1 hint graph or users"));
    let rows = analyze(&graph, 3).unwrap();
    assert_eq!(rows[0].hint, Err("PIX1 hint dynamic offset"));
    assert_eq!(rows[1].hint, Err("PIX1 hint root"));
    assert_eq!(rows[1].site, 2);
}
