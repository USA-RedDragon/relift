//! The instruction addresses of an outline as runs, kept as the bytes the
//! analysis cache writes: for each run the distance of its first address from
//! the first address of the run before (from the entry for the first), then its
//! count, both as LEB128. An x86 function, whose instructions are one granule
//! wide and never adjacent, takes two bytes per instruction.

use relift_ir::put_uvar;

/// Runs `(first, count)` in address order; see the module documentation.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Runs {
    entry: u64,
    last: u64,
    n: u32,
    bytes: Vec<u8>,
}

impl Runs {
    /// No runs, for a function whose entry is `entry`.
    pub fn new(entry: u64) -> Runs {
        Runs {
            entry,
            last: entry,
            n: 0,
            bytes: Vec::new(),
        }
    }

    /// Appends the run of `count` addresses from `first`, which must not lie
    /// before the first of the run before.
    pub fn push(&mut self, first: u64, count: u32) {
        put_uvar(&mut self.bytes, first.wrapping_sub(self.last));
        put_uvar(&mut self.bytes, u64::from(count));
        self.last = first;
        self.n += 1;
    }

    /// Frees the room reserved past the last run.
    pub fn shrink(&mut self) {
        self.bytes.shrink_to_fit();
    }

    /// The number of runs.
    pub fn len(&self) -> usize {
        self.n as usize
    }

    /// Whether there is no run.
    pub fn is_empty(&self) -> bool {
        self.n == 0
    }

    /// The first run.
    pub fn first(&self) -> Option<(u64, u32)> {
        self.iter().next()
    }

    /// The runs, in address order.
    pub fn iter(&self) -> impl Iterator<Item = (u64, u32)> + '_ {
        let mut at = 0;
        let mut last = self.entry;
        std::iter::from_fn(move || {
            if at >= self.bytes.len() {
                return None;
            }
            last = last.wrapping_add(uvar(&self.bytes, &mut at));
            let n = uvar(&self.bytes, &mut at) as u32;
            Some((last, n))
        })
    }
}

fn uvar(b: &[u8], at: &mut usize) -> u64 {
    let (mut v, mut shift) = (0u64, 0);
    loop {
        let x = b[*at];
        *at += 1;
        v |= u64::from(x & 0x7f) << shift;
        if x & 0x80 == 0 {
            return v;
        }
        shift += 7;
    }
}

/// The hash of a `Vec<(u64, u32)>` of the same runs, so keys made of it do
/// not change with the representation.
impl std::hash::Hash for Runs {
    fn hash<H: std::hash::Hasher>(&self, state: &mut H) {
        state.write_usize(self.len());
        for r in self.iter() {
            std::hash::Hash::hash(&r, state);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn runs_come_back_as_pushed() {
        let all = [(0x1000u64, 1u32), (0x1003, 7), (0x1100, 1), (0x900, 2)];
        let mut r = Runs::new(0x1000);
        for &(a, n) in &all {
            r.push(a, n);
        }
        r.shrink();
        assert_eq!(r.iter().collect::<Vec<_>>(), all);
        assert_eq!((r.len(), r.first()), (4, Some((0x1000, 1))));
        assert!(Runs::new(5).is_empty());
    }

    #[test]
    fn the_hash_is_a_vec_of_the_runs() {
        let all: Vec<(u64, u32)> = vec![(0x10, 1), (0x14, 3)];
        let mut r = Runs::new(0x10);
        for &(a, n) in &all {
            r.push(a, n);
        }
        let h = |x: &dyn Fn(&mut std::hash::DefaultHasher)| {
            let mut s = std::hash::DefaultHasher::new();
            x(&mut s);
            std::hash::Hasher::finish(&s)
        };
        assert_eq!(
            h(&|s| std::hash::Hash::hash(&r, s)),
            h(&|s| std::hash::Hash::hash(&all, s))
        );
    }
}
