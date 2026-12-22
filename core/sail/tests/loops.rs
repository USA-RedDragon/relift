use relift_sail::ast::{Expr, Lit};
use relift_sail::eval::{Cpu, E, Gen};
use relift_sail::model::Model;
use relift_sail::value::V;

#[derive(Default)]
struct Toy;
impl Cpu for Toy {
    fn cut(_: &mut Gen<'_, Self>, _: &str, _: &[V], _: Option<u32>) -> Result<Option<V>, E> {
        Ok(None)
    }
}

fn unit() -> Box<Expr> {
    Box::new(Expr::Lit(Lit::Unit))
}

fn boolean(value: bool) -> Box<Expr> {
    Box::new(Expr::Lit(Lit::Bool(value)))
}

fn assert_budget_error(expr: Expr) {
    let model = Model::default();
    let result = Gen::<Toy>::new(&model, 0, 0).eval(&expr, None);
    assert!(
        matches!(&result, Err(E::Fail(msg)) if msg.contains("step budget")),
        "{expr:?}: {result:?}"
    );
}

#[test]
fn nonterminating_while_fails_staging() {
    assert_budget_error(Expr::While(boolean(true), unit()));
}

#[test]
fn nonterminating_repeat_fails_staging() {
    assert_budget_error(Expr::Repeat(unit(), boolean(false)));
}

#[test]
fn loops_with_a_terminal_condition_finish() {
    let model = Model::default();
    for expr in [
        Expr::While(boolean(false), unit()),
        Expr::Repeat(unit(), boolean(true)),
    ] {
        let result = Gen::<Toy>::new(&model, 0, 0).eval(&expr, None);
        assert!(matches!(result, Ok(V::Unit)), "{expr:?}: {result:?}");
    }
}
