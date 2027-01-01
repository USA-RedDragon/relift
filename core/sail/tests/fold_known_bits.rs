//! `Cpu::FOLD_KNOWN_BITS`: a comparison of a slice of the instruction word
//! with a constant that differs from it in a known bit is a lift-time
//! result for a CPU that opts in, and stays a static condition on the
//! word for every other CPU.

use relift_sail::eval::{Cpu, E, Gen, R};
use relift_sail::model::Model;
use relift_sail::value::V;

fn mark(g: &mut Gen<'_, impl Cpu>, name: &str, a: &[V]) -> R<Option<V>> {
    if name != "mark" {
        return Ok(None);
    }
    let n = g.cint(&a[0])?;
    g.effect(format!("st.mark({n});"));
    Ok(Some(V::Unit))
}

#[derive(Default)]
struct Plain;

impl Cpu for Plain {
    fn cut(g: &mut Gen<'_, Self>, name: &str, a: &[V], _hint: Option<u32>) -> R<Option<V>> {
        mark(g, name, a)
    }
}

#[derive(Default)]
struct Folding;

impl Cpu for Folding {
    const FOLD_KNOWN_BITS: bool = true;

    fn cut(g: &mut Gen<'_, Self>, name: &str, a: &[V], _hint: Option<u32>) -> R<Option<V>> {
        mark(g, name, a)
    }
}

const BODY: &str = "if eq_bits(r, 0x4) then mark(1) else mark(2)";

fn generate<C: Cpu>(known: u64, value: u64) -> String {
    let mut m = Model::default();
    m.load_text(&format!(
        "val mark : int -> unit\n\
         val decode_toy : bits(8) -> unit\n\
         function clause decode_toy (0b0000 @ r : bits(4)) = {{\n  {BODY}\n}}\n"
    ));
    let clauses = match m.func("decode_toy") {
        Some(Ok(c)) => c,
        other => panic!("decode_toy does not parse: {:?}", other.map(|r| r.err())),
    };
    let mut g: Gen<'_, C> = Gen::new(&m, known, value);
    match g.run_decode(&clauses[0], 8) {
        Ok(()) | Err(E::Throw(_)) => g
            .take()
            .iter()
            .map(ToString::to_string)
            .collect::<Vec<_>>()
            .join("\n"),
        Err(e) => panic!("{e:?}"),
    }
}

#[test]
fn a_known_differing_bit_folds_the_comparison_when_the_cpu_opts_in() {
    let c = generate::<Folding>(0xF1, 0x01);
    assert!(!c.contains("st.mark(1)"), "{c}");
    assert!(c.contains("st.mark(2)"), "{c}");
    assert!(!c.contains("0x4"), "{c}");
}

#[test]
fn without_the_opt_in_the_comparison_stays_a_condition_on_the_word() {
    let c = generate::<Plain>(0xF1, 0x01);
    assert!(c.contains("st.mark(1)"), "{c}");
    assert!(c.contains("st.mark(2)"), "{c}");
}

#[test]
fn known_bits_that_agree_leave_the_comparison_to_the_unknown_ones() {
    let c = generate::<Folding>(0xF4, 0x04);
    assert!(c.contains("st.mark(1)"), "{c}");
    assert!(c.contains("st.mark(2)"), "{c}");
}

#[test]
fn integer_atoms_preserve_method_and_cast_precedence() {
    use relift_sail::ir::{cast, method};

    let m = Model::default();
    let g: Gen<'_, Plain> = Gen::new(&m, 0, 0);
    let int = |n| g.se(&V::Int(n)).unwrap();
    assert_eq!(int(-1).to_string(), "(-1i128)");
    assert_eq!(method(int(-1), "abs", vec![]).to_string(), "(-1i128).abs()");
    assert_eq!(cast(int(-1), "u32").to_string(), "(-1i128) as u32");
    assert_eq!(int(0).to_string(), "0i128");
    assert_eq!(
        method(int(2), "wrapping_add", vec![int(1)]).to_string(),
        "2i128.wrapping_add(1i128)"
    );
    let member = g.se(&V::Enum("Mode".into(), 3)).unwrap();
    assert_eq!(cast(member, "u32").to_string(), "3i128 as u32");
}
