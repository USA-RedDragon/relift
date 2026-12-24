//! Slices of the instruction word: a static local the evaluator names and
//! later drops again (a literal pattern folded bit by bit) must not leave
//! its name marked as a word slice, or a later static that reuses the name
//! is read as the word's bits.

use relift_sail::eval::{Cpu, E, Gen, R};
use relift_sail::model::Model;
use relift_sail::value::V;

#[derive(Default)]
struct Toy;

impl Cpu for Toy {
    fn cut(g: &mut Gen<'_, Self>, name: &str, a: &[V], _hint: Option<u32>) -> R<Option<V>> {
        if name != "mark" {
            return Ok(None);
        }
        let n = g.cint(&a[0])?;
        g.effect(format!("st.mark({n});"));
        Ok(Some(V::Unit))
    }
}

fn generate(body: &str, known: u64, value: u64) -> String {
    let mut m = Model::default();
    m.load_text(&format!(
        "val mark : int -> unit\n\
         val decode_toy : bits(8) -> unit\n\
         function clause decode_toy (0b11 @ r : bits(3) @ m : bits(3)) = {{\n  {}\n}}\n",
        body.replace('\n', "\n  ")
    ));
    let clauses = match m.func("decode_toy") {
        Some(Ok(c)) => c,
        other => panic!("decode_toy does not parse: {:?}", other.map(|r| r.err())),
    };
    let mut g: Gen<'_, Toy> = Gen::new(&m, known, value);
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

const BODY: &str = "match r {\n\
    0b100 => mark(9),\n\
    _ => ()\n\
};\n\
let a : bits(3) = xor_vec(r, 0b100);\n\
match a {\n\
    0b100 => mark(4),\n\
    _ => mark(0)\n\
}";

#[test]
fn a_dropped_slice_name_does_not_mark_a_later_static() {
    let c = generate(BODY, 0xE0, 0xC0);
    assert!(!c.contains("st.mark(9)"), "{c}");
    assert!(c.contains("st.mark(4)"), "{c}");
    assert!(c.contains("st.mark(0)"), "{c}");
}
