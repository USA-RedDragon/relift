use relift_sail::{ast::Expr, model::Model};

#[test]
fn lazy_parsing_uses_the_precedence_of_the_owning_model() {
    let mut low = Model::default();
    low.load_text("infixl 2 +\nfunction sample() = a + b * c");
    let mut high = Model::default();
    high.load_text("infixl 8 +\nfunction sample() = a + b * c");
    let a = low.func("sample").unwrap().unwrap();
    let b = high.func("sample").unwrap().unwrap();
    assert!(matches!(&a[0].body, Expr::Binop(op, _, _) if op == "+"));
    assert!(matches!(&b[0].body, Expr::Binop(op, _, _) if op == "*"));
}
