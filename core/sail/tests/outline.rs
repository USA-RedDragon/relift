//! Shared helpers for named Sail functions (`relift_sail::outline`): a
//! CPU that names a function gets one helper per call shape and a call per
//! call site, with its `foreach` kept as a loop; a CPU that names none, or
//! a function with an effect, is written inline as before.

use relift_sail::eval::{Cpu, E, Gen, R};
use relift_sail::model::Model;
use relift_sail::outline;
use relift_sail::stage::Stage;
use relift_sail::value::{K, V};

#[derive(Default)]
struct Named;
#[derive(Default)]
struct Plain;

fn cut<C: Cpu>(g: &mut Gen<'_, C>, name: &str, a: &[V]) -> R<Option<V>> {
    Ok(match name {
        "rd" => Some(g.dy(K::Bits(32), "st.get(X)")),
        "wr" => {
            let v = g.dx(&a[0])?;
            g.effect(format!("st.set(Y, {v});"));
            Some(V::Unit)
        }
        _ => None,
    })
}

impl Cpu for Named {
    fn cut(g: &mut Gen<'_, Self>, name: &str, a: &[V], _hint: Option<u32>) -> R<Option<V>> {
        cut(g, name, a)
    }
    fn outline(name: &str) -> bool {
        name == "step" || name == "noisy"
    }
}
impl Stage for Named {}

impl Cpu for Plain {
    fn cut(g: &mut Gen<'_, Self>, name: &str, a: &[V], _hint: Option<u32>) -> R<Option<V>> {
        cut(g, name, a)
    }
}
impl Stage for Plain {}

const MODEL: &str = "val rd : unit -> bits(32)\n\
val wr : bits(32) -> unit\n\
val step : bits(32) -> bits(32)\n\
function step (x) = {\n\
  var s : bits(32) = x;\n\
  foreach (i from 0 to 7) {\n\
    s = add_bits(xor_vec(s, sail_shiftleft(s, 1)), 0x00000003)\n\
  };\n\
  s\n\
}\n\
val noisy : bits(32) -> bits(32)\n\
function noisy (x) = { wr(x); x }\n\
val decode_toy : bits(8) -> unit\n";

fn generate<C: Stage>(body: &str) -> String {
    let mut m = Model::default();
    m.load_text(&format!(
        "{MODEL}function clause decode_toy (0b0000 @ r : bits(4)) = {{\n  {body}\n}}\n"
    ));
    let clauses = match m.func("decode_toy") {
        Some(Ok(c)) => c,
        other => panic!("decode_toy does not parse: {:?}", other.map(|r| r.err())),
    };
    let mut g: Gen<'_, C> = Gen::new(&m, 0xF0, 0);
    match g.run_decode(&clauses[0], 8) {
        Ok(()) => {}
        Err(E::Fail(e)) => panic!("{e}"),
        Err(e) => panic!("{e:?}"),
    }
    g.take()
        .iter()
        .map(ToString::to_string)
        .collect::<Vec<_>>()
        .join("\n")
}

#[test]
fn a_named_function_is_one_helper_with_its_loop_kept() {
    let code = generate::<Named>("let a = rd(); wr(step(a)); wr(step(xor_vec(a, 0x00000001)))");
    assert_eq!(code.matches("oh_step_").count(), 2, "{code}");
    assert!(
        !code.contains("BinOp::Shl"),
        "the body is not inline: {code}"
    );
    let helpers = outline::take::<Named>();
    assert_eq!(helpers.len(), 1, "one call shape, one helper");
    let h = &helpers[0].code;
    assert!(h.contains("for s"), "the foreach stays a loop: {h}");
    assert_eq!(h.matches("BinOp::Shl").count(), 1, "{h}");
}

#[test]
fn an_unnamed_function_or_one_with_an_effect_stays_inline() {
    let plain = generate::<Plain>("wr(step(rd()))");
    assert!(!plain.contains("oh_"), "{plain}");
    assert_eq!(plain.matches("BinOp::Shl").count(), 8, "unrolled: {plain}");
    assert!(outline::take::<Plain>().is_empty());
    let noisy = generate::<Named>("wr(noisy(rd()))");
    assert!(!noisy.contains("oh_"), "{noisy}");
    assert_eq!(noisy.matches("st.set(Y").count(), 2, "{noisy}");
    assert!(outline::take::<Named>().is_empty());
}
