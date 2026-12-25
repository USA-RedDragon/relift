//! Abstract values: a constant, a small set of constants, or anything.

use std::rc::Rc;

/// The most elements of a set.
pub const SET_MAX: usize = 256;
/// The most pairs an operation on two sets evaluates.
const PAIRS_MAX: usize = 4096;

/// An abstract value of at most 64 bits.
#[derive(Clone, Debug, PartialEq, Eq, Hash)]
pub enum Abs {
    /// One value.
    K(u64),
    /// One of these values: sorted, distinct, 2 to [`SET_MAX`] of them.
    S(Rc<[u64]>),
    /// Any value.
    T,
}

impl Abs {
    /// The value of `it`, normalised.
    pub fn of(it: impl IntoIterator<Item = u64>) -> Abs {
        let mut v: Vec<u64> = it.into_iter().collect();
        v.sort_unstable();
        v.dedup();
        match v.len() {
            0 => Abs::T,
            1 => Abs::K(v[0]),
            n if n > SET_MAX => Abs::T,
            _ => Abs::S(v.into()),
        }
    }

    /// The constant, if one.
    #[must_use]
    pub fn k(&self) -> Option<u64> {
        match self {
            Abs::K(v) => Some(*v),
            _ => None,
        }
    }

    /// Every value, when known.
    #[must_use]
    pub fn elems(&self) -> Option<Vec<u64>> {
        match self {
            Abs::K(v) => Some(vec![*v]),
            Abs::S(s) => Some(s.to_vec()),
            Abs::T => None,
        }
    }

    /// The least value holding both.
    #[must_use]
    pub fn join(&self, o: &Abs) -> Abs {
        if self == o {
            return self.clone();
        }
        match (self.elems(), o.elems()) {
            (Some(a), Some(b)) => Abs::of(a.into_iter().chain(b)),
            _ => Abs::T,
        }
    }

    /// `f` of every value.
    #[must_use]
    pub fn map(&self, f: impl Fn(u64) -> u64) -> Abs {
        match self.elems() {
            Some(v) => Abs::of(v.into_iter().map(f)),
            None => Abs::T,
        }
    }

    /// `f` of every pair of values.
    #[must_use]
    pub fn map2(&self, o: &Abs, f: impl Fn(u64, u64) -> u64) -> Abs {
        match (self.elems(), o.elems()) {
            (Some(a), Some(b)) if a.len() * b.len() <= PAIRS_MAX => Abs::of(
                a.iter()
                    .flat_map(|x| b.iter().map(|y| f(*x, *y)))
                    .collect::<Vec<_>>(),
            ),
            _ => Abs::T,
        }
    }

    /// The values masked to `m`.
    #[must_use]
    pub fn masked(&self, m: u64) -> Abs {
        self.map(|x| x & m)
    }

    /// The values of the set restricted to those `keep` holds; a value
    /// that is anything becomes `range` when `keep` gives one.
    #[must_use]
    pub fn restrict(&self, keep: impl Fn(u64) -> bool, range: Option<(u64, u64)>) -> Abs {
        match self.elems() {
            Some(v) => {
                let kept: Vec<u64> = v.into_iter().filter(|x| keep(*x)).collect();
                if kept.is_empty() {
                    self.clone()
                } else {
                    Abs::of(kept)
                }
            }
            None => match range {
                Some((lo, hi)) if hi >= lo && hi - lo < SET_MAX as u64 => Abs::of(lo..=hi),
                _ => Abs::T,
            },
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn sets_stay_small_and_sorted() {
        let a = Abs::of([3, 1, 2, 1]);
        assert_eq!(a.elems(), Some(vec![1, 2, 3]));
        assert_eq!(Abs::of([7]), Abs::K(7));
        assert_eq!(Abs::of(0..=(SET_MAX as u64)), Abs::T);
        assert_eq!(
            a.map2(&Abs::K(4), |x, y| x * y).elems(),
            Some(vec![4, 8, 12])
        );
        assert_eq!(
            Abs::T.restrict(|x| x < 4, Some((0, 3))).elems(),
            Some(vec![0, 1, 2, 3])
        );
        assert_eq!(a.restrict(|x| x >= 2, None).elems(), Some(vec![2, 3]));
        assert_eq!(Abs::K(1).join(&Abs::K(2)).elems(), Some(vec![1, 2]));
        assert_eq!(Abs::K(1).join(&Abs::T), Abs::T);
    }
}
