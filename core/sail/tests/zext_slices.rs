//! A field of the instruction word keeps its own width through
//! `zero_extend`: the extended value is still that field, so a later
//! extract, comparison or concatenation reads only the field's bits and
//! never the word bits above it.

use relift_sail::eval::{Cpu, E, Gen, R};
use relift_sail::model::Model;
use relift_sail::value::V;

#[derive(Default)]
struct Toy;

impl Cpu for Toy {
    const FOLD_KNOWN_BITS: bool = true;

    fn cut(g: &mut Gen<'_, Self>, name: &str, a: &[V], _hint: Option<u32>) -> R<Option<V>> {
        match name {
            "mark" => {
                let n = g.cint(&a[0])?;
                g.effect(format!("st.mark({n});"));
                Ok(Some(V::Unit))
            }
            "put" => {
                g.effect(format!("st.put({:?});", a[0]));
                Ok(Some(V::Unit))
            }
            _ => Ok(None),
        }
    }
}

fn generate(body: &str, known: u64, value: u64) -> String {
    let mut m = Model::default();
    m.load_text(&format!(
        "val mark : int -> unit\n\
         val put : bits(8) -> unit\n\
         val eq_bits : (bits(8), bits(8)) -> bool\n\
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

/// The word reads `(w >> lo) & mask` in `c`, as `(lo, mask width)`.
fn word_reads(c: &str) -> Vec<(u32, u32)> {
    let mut out = Vec::new();
    for l in c.lines() {
        let Some(i) = l.find("(w >> ") else {
            continue;
        };
        let rest = &l[i + 6..];
        let Some((lo, rest)) = rest.split_once(')') else {
            continue;
        };
        let Some(m) = rest.trim_start().strip_prefix("& 0x") else {
            continue;
        };
        let m: String = m.chars().take_while(char::is_ascii_hexdigit).collect();
        let m = u128::from_str_radix(&m, 16).unwrap();
        out.push((lo.trim().parse().unwrap(), 128 - m.leading_zeros()));
    }
    out
}

/// Every word read stays inside `r` (bits 3..6) or `m` (bits 0..3).
fn assert_field_reads(c: &str) {
    for (lo, w) in word_reads(c) {
        let ok = matches!(
            (lo, w),
            (3, 1..=3) | (4, 1..=2) | (5, 1) | (0, 1..=3) | (1, 1..=2) | (2, 1)
        );
        assert!(ok, "word read ({lo}, {w}) leaves its field:\n{c}");
    }
}

#[test]
fn an_extract_of_an_extended_field_reads_only_the_field() {
    let c = generate(
        "let x : bits(8) = zero_extend(r, 8);\nput(zero_extend(slice(x, 0, 6), 8))",
        0xC0,
        0xC0,
    );
    assert_field_reads(&c);
}

#[test]
fn a_comparison_of_an_extended_field_ignores_the_word_bits_above_it() {
    let c = generate(
        "if eq_bits(zero_extend(r, 8), 0x05) then mark(1) else mark(2)",
        0xC0,
        0xC0,
    );
    assert!(c.contains("st.mark(1)"), "{c}");
    assert!(c.contains("st.mark(2)"), "{c}");
}

#[test]
fn a_concatenation_onto_an_extended_field_keeps_its_zero_bit() {
    let c = generate("put(zero_extend(0b1 @ zero_extend(m, 4), 8))", 0xF8, 0xD8);
    assert_field_reads(&c);
}
