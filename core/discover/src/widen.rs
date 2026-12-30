//! Merge the common parts of two paths after the distinct-state budget runs out.

use std::collections::BTreeMap;
use std::rc::Rc;

use crate::word::Abs;

/// A call still on the path, with guest-sized addresses and stack pointers.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct Frame<R, S> {
    /// Where the call returns.
    pub ret: R,
    /// Stack pointer after the push, when known.
    pub sp: Option<S>,
}

impl<R, S> Frame<R, S> {
    /// Keep the newest frames before keying a path, remembering any lost history.
    pub fn trim(frames: &mut Vec<Self>, limit: usize, cut: &mut bool) {
        if frames.len() > limit {
            frames.drain(..frames.len() - limit);
            *cut = true;
        }
    }
}

fn value(a: &Abs, b: &Abs) -> Abs {
    if a == b {
        return a.clone();
    }
    let (mask, bits) = a.join(b).known();
    Abs::bits(mask, bits)
}

/// Preserve equal slots and reduce changing ones to common known bits.
#[must_use]
pub fn registers(a: &[Abs], b: &[Abs]) -> Vec<Abs> {
    a.iter().zip(b).map(|(x, y)| value(x, y)).collect()
}

/// Only an address written on both paths is still known to have been written.
#[must_use]
pub fn memory(a: &BTreeMap<u32, Abs>, b: &BTreeMap<u32, Abs>) -> Rc<BTreeMap<u32, Abs>> {
    Rc::new(
        a.iter()
            .filter_map(|(addr, x)| b.get(addr).map(|y| (*addr, value(x, y))))
            .collect(),
    )
}

/// The path key already matches the return addresses, but not the stack pointers.
#[must_use]
pub fn frames<R: Copy, S: Copy + Eq>(a: &[Frame<R, S>], b: &[Frame<R, S>]) -> Vec<Frame<R, S>> {
    a.iter()
        .zip(b)
        .map(|(x, y)| Frame {
            ret: x.ret,
            sp: if x.sp == y.sp { x.sp } else { None },
        })
        .collect()
}
