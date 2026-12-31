use super::*;

const GT: u32 = 0xbf08_ff00;
const SKIP: u32 = 0xbf84_0002;
const SAVE: u32 = 0xbe94_0302;
const CLEAR: u32 = 0xbe82_0380;
const CLOBBER: u32 = 0x8816_8080;
const ADD: u32 = 0x8102_8014;
const SUB: u32 = 0x8182_8014;
const HIGH: u32 = 0x52ba_7654;

fn leader(extra: &[u32]) -> Vec<u32> {
    let mut code = program(false);
    code[10] += extra.len() as u32;
    code.splice(11..11, extra.iter().copied());
    code
}

/// Preserve the vertex count through s20 only when s0 exceeds the threshold.
/// The intervening OR kills SCC. The second test must recompute it.
fn guarded(limit: u32) -> Vec<u32> {
    vec![
        GT, limit, SKIP, SAVE, CLEAR, CLOBBER, GT, limit, SKIP, ADD, SUB,
    ]
}

#[test]
fn repeated_compare() {
    for (name, limit) in [("taken", HIGH), ("fall", 14)] {
        let words = leader(&guarded(limit));
        let c = contract(&words);
        assert!(
            analyze(c.graph(), 9)
                .unwrap()
                .iter()
                .any(|site| site.register == Scalar(20) && site.verdict == Verdict::Entry(1))
        );
        let key = requirements(&c).expect("repeated compare must rule out an uninitialized read");
        assert_eq!(key.scalars, USERS);
        let mut wrong = USERS;
        wrong[0] = 20;
        assert_eq!(
            key.entry_users(&c, &wrong).unwrap_err(),
            "FAST user placement"
        );
        for waves in [1, 2] {
            let module = emit(&c, waves, &USERS, false).unwrap();
            assert_eq!(module.entry_users, USERS);
            assert_eq!(module.controls.users(), 9);
            fixture("reader", "spv", &module.reader);
            Case::default().check(&format!("cap_{name}{waves}"), &module);
        }
    }
}

/// Invert only the second authored compare in a test copy of the SPIR-V.
/// This forces the impossible read edge. Fail before any window load.
#[test]
fn violated_guard_faults() {
    let words = leader(&guarded(HIGH));
    let c = contract(&words);
    let mut module = emit(&c, 1, &USERS, false).unwrap();
    let mut stream = &mut module.compute[5..];
    let mut literal = None;
    let mut comparisons = 0;
    while let Some(&word) = stream.first() {
        let (i, rest) = stream.split_at_mut((word >> 16) as usize);
        stream = rest;
        match word as u16 {
            op::CONSTANT if i.len() == 4 && i[3] == HIGH => literal = Some(i[2]),
            op::U_GREATER_THAN if Some(i[4]) == literal => {
                comparisons += 1;
                if comparisons == 2 {
                    i[0] = (word & 0xffff_0000) | u32::from(op::U_LESS_THAN);
                }
            }
            _ => {}
        }
    }
    assert_eq!(comparisons, 2);
    Case {
        offset: Some((1 << 6, 0)),
        ..Case::default()
    }
    .check("cap_fault", &module);
}

fn refuses(extra: &[u32]) {
    let words = leader(extra);
    let c = contract(&words);
    assert_eq!(requirements(&c).unwrap_err(), "FAST user capacity");
    assert_eq!(
        emit(&c, 1, &USERS, false).unwrap_err(),
        "FAST user capacity"
    );
}

#[test]
fn changing_a_source_or_edge_retains_the_read() {
    for (at, word) in [
        (6, GT | 1),
        (6, GT ^ 0x10000),
        (7, 0),
        (8, SKIP ^ 0x10000),
        (5, 0xbe80_03c1),
        (5, 0xbe80_04c1),
        (3, ADD),
    ] {
        let mut input = guarded(HIGH);
        input[at] = word;
        refuses(&input);
    }
    let mut high = guarded(HIGH);
    high[0] |= 1;
    high[6] |= 1;
    high[5] = 0xbe80_04c1;
    refuses(&high);
    let mut killed = guarded(HIGH);
    killed.insert(8, 0x8816_8180);
    refuses(&killed);
    let mut arm = guarded(HIGH);
    arm.splice(5..6, [0xbf86_0001, 0xbe80_03c1]);
    refuses(&arm);
}

#[test]
fn existing_roster_is_preserved() {
    let words = leader(&guarded(HIGH));
    let c = Contract::check(graph(&words), with_users(12)).unwrap();
    let users = [0, 1, 2, 4, 5, 6, 7, 8, 9, 20, 21, 22];
    let module = emit(&c, 1, &users, false).unwrap();
    assert_eq!(module.entry_users, users[..10]);
    assert_eq!(module.unsupplied_users, [21, 22]);
}

#[test]
fn no_cross_turn_proof() {
    let mut words = loops::counted(&[]);
    let prefix = guarded(HIGH);
    words[10] += prefix.len() as u32;
    words.splice(11..11, prefix);
    let c = Contract::check(graph(&words), with_users(11)).unwrap();
    assert!(c.graph().cyclic());
    assert_eq!(requirements(&c).unwrap_err(), "FAST user capacity");
}

#[test]
fn predicate_budget_refuses() {
    let mut input = Vec::new();
    for n in 0..33_u32 {
        let skip = 3 * (32 - n) + 1;
        input.extend([GT, n, 0xbf84_0000 | skip]);
    }
    input.push(ADD);
    let words = leader(&input);
    let c = contract(&words);
    assert_eq!(requirements(&c).unwrap_err(), "FAST scalar predicate limit");
}
