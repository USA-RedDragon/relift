//! Shared helpers for whole Sail functions.
//!
//! The staged evaluator writes every Sail function inline, so a circuit the
//! model calls from many places (a CPU's float adder, multiplier, divider or
//! square root, once per vector lane and per operation) is written again at
//! each call. A CPU layer names the functions that become helpers instead
//! ([`crate::eval::Cpu::outline`]); every other call is written inline as
//! before, so a CPU that names none gets the same templates.
//!
//! A call is outlined when each of its arguments is dynamic or concrete
//! (static arguments, which depend on instruction bits, keep it inline) and
//! at least one is dynamic. The helper is the function evaluated once on
//! dynamic parameters, with the call's concrete arguments fixed: one helper
//! per function, argument types and concrete values. It must give one
//! dynamic value and do nothing else: no effect, no register read or write,
//! no cut function, no exception; a function that does any of these, or
//! folds to a constant, stays inline. Helpers call the helpers of the
//! functions they call. The call site is `let vN = oh_<fn>_<n>(b, ...);`.
//!
//! The helper makes the builder calls the inline code would make for a
//! call with all its arguments dynamic, in the same order; what the inline
//! code could fold for that one call site (an operand that is the same value
//! twice, a result bit nothing reads) is built and left to the IR's own
//! passes, so the lifted IR has the same values for the same guest state.

use std::cell::RefCell;
use std::collections::HashMap;
use std::rc::Rc;

use crate::eval::{Cpu, E, Gen, R};
use crate::ir::{self, Ex, Stmt};
use crate::stage::{self, Line, Stage, Template};
use crate::value::{K, V};

/// The name prefix of every helper; a call of one is a pure definition.
pub const PREFIX: &str = "oh_";

/// One helper: its name, parameters (local names), statements and result.
struct Helper {
    name: String,
    params: Vec<Rc<str>>,
    body: Vec<Stmt>,
    ret: Rc<str>,
}

#[derive(Default)]
struct Registry {
    /// The helper of each call shape (`None`: the function stays inline).
    by_key: HashMap<String, Option<(String, K)>>,
    /// The helpers in the order they were made.
    made: Vec<Helper>,
}

thread_local! {
    static REG: RefCell<Registry> = RefCell::new(Registry::default());
}

/// The shape of an argument in a helper's key, or `None` when the argument
/// keeps the call inline.
fn arg_key(v: &V) -> Option<String> {
    Some(match v {
        V::D(k, _) => format!("d{k:?}"),
        V::Unit | V::Bool(_) | V::Int(_) | V::Bits(..) => format!("{v:?}"),
        _ => return None,
    })
}

/// The helper call for `name` on `args`, or `None` to write it inline.
pub(crate) fn call<C: Cpu>(
    g: &mut Gen<'_, C>,
    name: &str,
    args: &[V],
    hint: Option<u32>,
) -> R<Option<V>> {
    let mut key = format!("{name}/{hint:?}");
    for a in args {
        match arg_key(a) {
            Some(k) => {
                key.push('/');
                key.push_str(&k);
            }
            None => return Ok(None),
        }
    }
    if !args.iter().any(|a| matches!(a, V::D(..))) {
        return Ok(None);
    }
    let known = REG.with(|r| r.borrow().by_key.get(&key).cloned());
    let made = match known {
        Some(m) => m,
        None => {
            let m = make(g, name, args);
            REG.with(|r| r.borrow_mut().by_key.insert(key, m.clone()));
            m
        }
    };
    let Some((helper, k)) = made else {
        return Ok(None);
    };
    let mut call_args = vec![ir::atom("b")];
    for a in args {
        if let V::D(_, n) = a {
            call_args.push(Ex::Atom(n.clone()));
        }
    }
    Ok(Some(g.dy(k, Ex::Call(helper.into(), call_args))))
}

/// Whether `t` is a line of a loop [`Gen`] kept as a loop: a carried
/// local's declaration or update, the loop's head or its end.
fn is_loop_line(t: &str) -> bool {
    t.starts_with("let mut rl") || t.starts_with("rl") || t.starts_with("for s") || t == "}"
}

/// Makes the helper of `name` for arguments shaped like `args`, or gives
/// `None` when the function must stay inline.
fn make<C: Cpu>(g: &Gen<'_, C>, name: &str, args: &[V]) -> Option<(String, K)> {
    let mut h: Gen<'_, C> = Gen::new(g.m, 0, 0);
    h.roll = true;
    let mut params = Vec::new();
    let pargs: Vec<V> = args
        .iter()
        .enumerate()
        .map(|(i, a)| match a {
            V::D(k, _) => {
                let p: Rc<str> = format!("p{i}").into();
                params.push(p.clone());
                V::D(*k, p)
            }
            _ => a.clone(),
        })
        .collect();
    let r = h.invoke_plain(name, pargs);
    let (k, ret) = match r {
        Ok(V::D(k, n)) => (k, n),
        Ok(_) | Err(E::Throw(_) | E::Fail(_) | E::Split(_) | E::See | E::NoMatch) => {
            return None;
        }
    };
    if h.touched_state() {
        return None;
    }
    let body = h.take();
    let pure = body.iter().all(|s| {
        matches!(s, Stmt::Let { ty: None, rhs, .. }
            if matches!(rhs, Ex::Call(f, _) if f.starts_with("b.") || f.starts_with(PREFIX))
                || matches!(rhs, Ex::If(..))
                || matches!(rhs, Ex::Text(t) if t.starts_with("b.")))
            || matches!(s, Stmt::Let { ty: Some(_), .. })
            || matches!(s, Stmt::Text(t) if is_loop_line(t))
    });
    if !pure {
        return None;
    }
    let helper = REG.with(|r| {
        let mut r = r.borrow_mut();
        let n = r.made.len();
        let hn = format!(
            "{PREFIX}{}_{n}",
            name.replace(|c: char| !c.is_ascii_alphanumeric() && c != '_', "_")
        );
        r.made.push(Helper {
            name: hn.clone(),
            params,
            body,
            ret,
        });
        hn
    });
    Some((helper, k))
}

/// The helpers made so far on this thread, as templates in the order they
/// were made, with their unread definitions dropped; clears the registry.
#[must_use]
pub fn take<C: Stage>() -> Vec<Template> {
    let reg = REG.with(|r| std::mem::take(&mut *r.borrow_mut()));
    reg.made
        .into_iter()
        .map(|h| {
            let mut lines = h.body;
            lines.push(Stmt::Text(format!("return {};", h.ret).into()));
            let lines = stage::drop_dead::<C>(lines);
            let params: Vec<String> = h
                .params
                .iter()
                .map(|p| format!("{p}: relift_ir::Value"))
                .collect();
            let mut code = vec![
                Line::Raw(format!("/// The Sail function `{}`, shared.", h.name)),
                Line::Raw(format!(
                    "pub(super) fn {}(b: &mut Builder, {}) -> relift_ir::Value {{",
                    h.name,
                    params.join(", ")
                )),
            ];
            code.extend(lines.into_iter().map(Line::Stmt));
            code.push(Line::Raw("}".into()));
            Template::new(code)
        })
        .collect()
}
