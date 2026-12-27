//! Generate the shared decoder from the short and extended Teak Sail mappings.

mod control;

use relift_sail::{ast::Expr, model::Model, stage};
use std::fmt::Write;

fn generate() -> String {
    let mut model = Model::default();
    model.load_text(include_str!("../teak.sail"));
    let mut out = String::from("pub(super) const ROWS: &[(u16, u16, usize, &str, usize)] = &[\n");
    for bits in [16, 32] {
        let name = format!("encdec{bits}");
        let rows = model.decode_rows(&name, bits).expect("Teak mapping");
        assert!(!rows.is_empty());
        let clauses = rows
            .iter()
            .map(|r| {
                assert!(r.guard.is_none());
                (String::new(), r.clause(r.value.clone()))
            })
            .collect();
        model.define("decode", clauses);
        let patterns = stage::clauses(&model, "decode", bits);
        assert_eq!(patterns.len(), rows.len());
        for pattern in patterns {
            let Expr::Call(ctor, _) = &rows[pattern.index].value else {
                panic!("expected constructor")
            };
            let (id, mnemonic) = ctor.strip_prefix('T').unwrap().split_once('_').unwrap();
            let id = id.parse::<usize>().unwrap();
            let shift = bits - 16;
            let mask = pattern.mask >> shift;
            assert_eq!(mask << shift, pattern.mask);
            let value = pattern.value >> shift;
            let words = bits / 16;
            #[cfg(test)]
            for word in [value, value | (!mask & 0xffff)] {
                assert_eq!(
                    relift_cpu_teak::decode(word as u16),
                    Some((id, mnemonic, words as usize))
                );
            }
            writeln!(
                out,
                "    (0x{mask:04x}, 0x{value:04x}, {id}, {mnemonic:?}, {words}),"
            )
            .unwrap();
        }
    }
    out.push_str("];\n");
    out
}

fn main() {
    match std::env::args().nth(1).as_deref() {
        None => print!("{}", generate()),
        Some("control") => print!("{}", control::generate()),
        _ => panic!("expected control or no argument"),
    }
}

#[test]
fn committed_decoder_is_current() {
    assert_eq!(generate(), include_str!("../../src/generated.rs"));
}
