//! Abstract values: a known constant, a known function of one unknown byte
//! (a symbol, with the set of values it can still have), or unknown.
//!
//! A function of one symbol keeps the values read from a table by one
//! index correlated, so the high and low bytes of a jump table entry, or
//! the two bytes pushed before an `RTS`, give exactly the table's targets,
//! and a branch on a comparison of the index narrows them.

use std::rc::Rc;

/// The values a symbol can have: a set of bytes.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub struct Dom(pub [u64; 4]);

impl Dom {
    /// Every byte.
    pub const ALL: Dom = Dom([u64::MAX; 4]);
    /// Nothing.
    pub const NONE: Dom = Dom([0; 4]);

    /// The values below `n`.
    #[must_use]
    pub fn below(n: u32) -> Dom {
        let mut d = Dom::NONE;
        for i in 0..n.min(256) {
            d.insert(i as u8);
        }
        d
    }

    /// Adds `i`.
    pub fn insert(&mut self, i: u8) {
        self.0[usize::from(i >> 6)] |= 1 << (i & 63);
    }

    /// Whether `i` is in the set.
    #[must_use]
    pub fn has(&self, i: u8) -> bool {
        self.0[usize::from(i >> 6)] >> (i & 63) & 1 != 0
    }

    /// The values, in order.
    pub fn iter(self) -> impl Iterator<Item = u8> {
        (0u16..256).map(|i| i as u8).filter(move |i| self.has(*i))
    }

    /// Whether the set is empty.
    #[must_use]
    pub fn is_empty(&self) -> bool {
        self.0 == [0; 4]
    }

    /// The union.
    #[must_use]
    pub fn or(self, o: Dom) -> Dom {
        Dom(std::array::from_fn(|k| self.0[k] | o.0[k]))
    }
}

/// An abstract value of up to 32 bits.
#[derive(Clone, Debug, PartialEq, Eq, Hash)]
pub enum V {
    /// A constant.
    K(u32),
    /// Symbol `.0`'s value `i` gives `.1[i]`.
    M(u32, Rc<[u32; 256]>),
    /// Unknown.
    T,
}

impl V {
    /// The constant, when the value is one.
    #[must_use]
    pub fn k(&self) -> Option<u32> {
        match self {
            V::K(k) => Some(*k),
            _ => None,
        }
    }

    /// The values over `dom` (the symbol's set), or `None` when unknown.
    #[must_use]
    pub fn values(&self, dom: impl Fn(u32) -> Dom) -> Option<Vec<u32>> {
        match self {
            V::K(k) => Some(vec![*k]),
            V::M(s, f) => {
                let mut v: Vec<u32> = dom(*s).iter().map(|i| f[usize::from(i)]).collect();
                v.sort_unstable();
                v.dedup();
                Some(v)
            }
            V::T => None,
        }
    }

    /// The identity function of symbol `s`.
    #[must_use]
    pub fn sym(s: u32) -> V {
        V::M(s, Rc::new(std::array::from_fn(|i| i as u32)))
    }
}

/// Applies `f` to `args` pointwise over symbol values in `dom`: constants
/// stay constants, functions of one symbol stay functions of it (or become
/// a constant when every value agrees), anything else is unknown.
pub fn lift(args: &[&V], dom: &dyn Fn(u32) -> Dom, f: &dyn Fn(&[u32]) -> u32) -> V {
    let mut sym: Option<(u32, &Rc<[u32; 256]>)> = None;
    for a in args {
        match a {
            V::T => return V::T,
            V::K(_) => {}
            V::M(s, m) => match sym {
                None => sym = Some((*s, m)),
                Some((t, _)) if t == *s => {}
                Some(_) => return V::T,
            },
        }
    }
    let Some((s, _)) = sym else {
        let ks: Vec<u32> = args.iter().map(|a| a.k().unwrap_or(0)).collect();
        return V::K(f(&ks));
    };
    let d = dom(s);
    let mut out = [0u32; 256];
    let mut first: Option<u32> = None;
    let mut same = true;
    let mut ks = vec![0u32; args.len()];
    for i in d.iter() {
        for (k, a) in args.iter().enumerate() {
            ks[k] = match a {
                V::K(c) => *c,
                V::M(_, m) => m[usize::from(i)],
                V::T => 0,
            };
        }
        let r = f(&ks);
        out[usize::from(i)] = r;
        match first {
            None => first = Some(r),
            Some(x) if x != r => same = false,
            _ => {}
        }
    }
    match first {
        None => V::T,
        Some(x) if same => V::K(x),
        Some(_) => V::M(s, Rc::new(out)),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn two_bytes_read_by_one_index_stay_correlated() {
        let all = |_| Dom::below(3);
        let x = V::sym(0);
        let lo = lift(&[&x], &all, &|a| [0x10, 0x20, 0x30][a[0] as usize]);
        let hi = lift(&[&x], &all, &|a| [0xA0, 0xB0, 0xC0][a[0] as usize]);
        let w = lift(&[&hi, &lo], &all, &|a| a[0] << 8 | a[1]);
        assert_eq!(w.values(all), Some(vec![0xA010, 0xB020, 0xC030]));
        assert_eq!(lift(&[&x, &V::T], &all, &|a| a[0]), V::T);
        assert_eq!(lift(&[&x], &all, &|_| 7), V::K(7));
    }
}
