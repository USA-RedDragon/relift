//! Shifts of a value wider than 128 bits by an amount the evaluator knows
//! only at lift time or at run time: they lower to 128-bit parts (each part
//! of the result ORs two shifts of each neighbor part), and arithmetic
//! shifts of such values stop generation instead of guessing. The values
//! the lowering computes are checked by the x86 AVX known answers (VPERMD,
//! VPERMILPS, VPALIGNR, VPEXTR on YMM).

use relift_sail::eval::{Cpu, E, Gen, R};
use relift_sail::model::Model;
use relift_sail::value::{K, V};
use std::rc::Rc;

#[derive(Default)]
struct Toy;

impl Cpu for Toy {
    fn cut(g: &mut Gen<'_, Self>, name: &str, a: &[V], _hint: Option<u32>) -> R<Option<V>> {
        Ok(match name {
            "rd" => {
                let lo = g.dy(K::Bits(128), "st.get(LO)");
                let hi = g.dy(K::Bits(128), "st.get(HI)");
                Some(V::Wide(Rc::new(vec![lo, hi])))
            }
            "amount" => Some(g.dy(K::Bits(8), "st.get(N)")),
            "wr" => {
                let v = g.extract(&a[0], &V::Int(0), 32)?;
                let v = g.dx(&v)?;
                g.effect(format!("st.set(X, {v});"));
                Some(V::Unit)
            }
            _ => None,
        })
    }
}

fn generate(body: &str) -> Result<String, String> {
    let mut m = Model::default();
    m.load_text(&format!(
        "val rd : unit -> bits(256)\n\
         val amount : unit -> bits(8)\n\
         val wr : bits(256) -> unit\n\
         val decode_toy : bits(8) -> unit\n\
         function clause decode_toy (0b0000 @ r : bits(4)) = {{\n  {body}\n}}\n"
    ));
    let clauses = match m.func("decode_toy") {
        Some(Ok(c)) => c,
        other => panic!("decode_toy does not parse: {:?}", other.map(|r| r.err())),
    };
    let mut g: Gen<'_, Toy> = Gen::new(&m, 0xF0, 0);
    match g.run_decode(&clauses[0], 8) {
        Ok(()) | Err(E::Throw(_)) => Ok(g
            .take()
            .iter()
            .map(ToString::to_string)
            .collect::<Vec<_>>()
            .join("\n")),
        Err(E::Fail(e)) => Err(e),
        Err(e) => Err(format!("{e:?}")),
    }
}

fn count(c: &str, op: &str) -> usize {
    c.matches(&format!("BinOp::{op},")).count()
}

#[test]
fn a_run_time_right_shift_lowers_to_parts() {
    let c = generate("wr(shift_bits_right(rd(), amount()))").expect("generates");
    assert!(c.contains("st.set(X, "), "{c}");
    assert_eq!(count(&c, "LShr"), 3, "{c}");
    assert_eq!(count(&c, "Shl"), 3, "{c}");
}

#[test]
fn a_run_time_left_shift_lowers_to_parts() {
    let c = generate("wr(shift_bits_left(rd(), amount()))").expect("generates");
    assert_eq!(count(&c, "Shl"), 3, "{c}");
    assert_eq!(count(&c, "LShr"), 3, "{c}");
}

#[test]
fn a_lift_time_shift_lowers_to_parts() {
    let c = generate("wr(shift_bits_right(rd(), 0b000 @ r @ 0b0))").expect("generates");
    assert_eq!(count(&c, "LShr"), 3, "{c}");
}

#[test]
fn a_concrete_shift_needs_no_ir_shift() {
    let c = generate("wr(shift_bits_right(rd(), 0xA0))").expect("generates");
    assert_eq!(count(&c, "LShr") + count(&c, "Shl"), 0, "{c}");
}

#[test]
fn a_wide_arithmetic_shift_is_refused() {
    let e = generate("wr(shift_bits_right_arith(rd(), amount()))").expect_err("refused");
    assert!(e.contains("arithmetic"), "{e}");
}
