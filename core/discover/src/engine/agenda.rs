//! Distinct paths, joined states and deferred continuations for mapped discovery.
use std::collections::{HashMap, VecDeque};
use std::hash::Hash;

/// Domain operations for a retained path. Exact snapshots may use a compact layout.
pub trait PathState: Clone {
    type Snapshot;
    fn save(self) -> Self::Snapshot;
    fn load(saved: &Self::Snapshot) -> Self;
    fn matches(&self, saved: &Self::Snapshot) -> bool;
    fn include(&mut self, saved: &Self::Snapshot);
    fn merge(&mut self, incoming: Self, widen: bool) -> bool;
    /// Whether transfers read the latest join or each queued revision.
    const LATEST: bool = true;
    /// Drop exact snapshots on joining; queued revisions own their state.
    const RETIRE: bool = false;
}

/// Full snapshots kept until a join, with each queued revision owned by the queue.
pub trait WideningState: Clone + PartialEq {
    /// Combine two paths using the machine's widening policy.
    #[must_use]
    fn widen_with(&self, other: &Self) -> Self;
}

impl<S: WideningState> PathState for S {
    type Snapshot = Self;
    const LATEST: bool = false;
    const RETIRE: bool = true;
    fn save(self) -> Self {
        self
    }
    fn load(saved: &Self) -> Self {
        saved.clone()
    }
    fn matches(&self, saved: &Self) -> bool {
        self == saved
    }
    fn include(&mut self, saved: &Self) {
        *self = self.widen_with(saved);
    }
    #[inline]
    fn merge(&mut self, incoming: Self, _: bool) -> bool {
        let next = self.widen_with(&incoming);
        if *self == next {
            return false;
        }
        *self = next;
        true
    }
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Order {
    Forward,
    Requested,
    Reversed,
}

thread_local! {
    static ORDER: std::cell::Cell<Order> = const { std::cell::Cell::new(Order::Forward) };
}

/// Compare two fresh analyses, reversing queue removal before any frontier ordering.
pub fn check_order<T>(run: impl Fn() -> T, compare: impl FnOnce(&T, &T)) -> T {
    struct Restore(Order);
    impl Drop for Restore {
        fn drop(&mut self) {
            ORDER.set(self.0);
        }
    }
    let reset = Restore(ORDER.replace(Order::Forward));
    let fifo = run();
    ORDER.set(Order::Requested);
    let lifo = run();
    assert!(ORDER.get() == Order::Reversed, "no reversed agenda");
    drop(reset);
    compare(&fifo, &lifo);
    fifo
}

enum Visit<S> {
    Exact(usize),
    Latest,
    Revision(Box<S>),
}

/// Enqueue a path once per distinct snapshot and then on each changing join.
pub struct Agenda<K, S: PathState, R> {
    paths: HashMap<K, Vec<S::Snapshot>>,
    joined: HashMap<K, (S, u16)>,
    work: VecDeque<(K, Visit<S>)>,
    deferred: Vec<R>,
    distinct: usize,
    history: bool,
    reverse: bool,
    widen_after: u16,
    limit: u64,
    steps: u64,
}

impl<K: Clone + Eq + Hash, S: PathState, R> Agenda<K, S, R> {
    pub fn new(distinct: usize, history: bool, widen_after: u16, limit: u64) -> Self {
        assert!(!S::RETIRE || (!S::LATEST && history));
        Self {
            paths: HashMap::new(),
            joined: HashMap::new(),
            work: VecDeque::new(),
            deferred: Vec::new(),
            distinct,
            history,
            reverse: match ORDER.get() {
                Order::Forward => false,
                Order::Requested | Order::Reversed => {
                    ORDER.set(Order::Reversed);
                    true
                }
            },
            widen_after,
            limit,
            steps: 0,
        }
    }
    pub fn seen(&self, key: K) -> bool {
        self.paths.contains_key(&key) || self.joined.contains_key(&key)
    }
    /// Count distinct addresses and contexts, including those already joined.
    pub fn keys(&self) -> usize {
        if S::RETIRE {
            self.paths.len() + self.joined.len()
        } else {
            self.paths.len()
                + self
                    .joined
                    .keys()
                    .filter(|k| !self.paths.contains_key(*k))
                    .count()
        }
    }
    /// Revisit a reader after an input changes without admitting another path.
    pub fn requeue(&mut self, key: &K) {
        if let Some((state, _)) = self.joined.get(key) {
            self.work
                .push_back((key.clone(), Visit::Revision(Box::new(state.clone()))));
        } else if let Some(paths) = self.paths.get(key) {
            for saved in paths {
                self.work
                    .push_back((key.clone(), Visit::Revision(Box::new(S::load(saved)))));
            }
        }
    }
    pub fn joins(&self) -> usize {
        self.joined.len()
    }
    pub fn steps(&self) -> u64 {
        self.steps
    }
    pub fn pending(&self) -> bool {
        !self.work.is_empty()
    }
    pub fn truncated(&self) -> bool {
        self.steps == self.limit && self.pending()
    }
    pub fn defer(&mut self, ret: R) {
        self.deferred.push(ret);
    }
    /// Only resume deferred calls once ordinary edges have reached a fixpoint.
    pub fn ready(&mut self) -> Vec<R> {
        if self.pending() {
            Vec::new()
        } else {
            std::mem::take(&mut self.deferred)
        }
    }
    pub fn push(&mut self, key: K, state: S) {
        self.push_with(key, state, |current, incoming, visits, threshold| {
            *visits = visits.saturating_add(1);
            current.merge(incoming, *visits > threshold)
        });
    }
    pub(super) fn frontier(&mut self, keys: &mut Vec<K>)
    where
        K: Ord,
    {
        keys.extend(self.work.drain(..).map(|(key, _)| key));
        if self.reverse {
            keys.reverse();
        }
        keys.sort_unstable();
        keys.dedup();
    }
    pub(super) fn latest(&self, key: K) -> S {
        self.joined[&key].0.clone()
    }
    pub(super) fn push_with(
        &mut self,
        key: K,
        mut state: S,
        merge: impl FnOnce(&mut S, S, &mut u16, u16) -> bool,
    ) -> bool {
        use std::collections::hash_map::Entry;
        let slot = self.joined.entry(key.clone());
        if self.distinct != 0 && (S::LATEST || matches!(slot, Entry::Vacant(_))) {
            let paths = self.paths.entry(key.clone()).or_default();
            if paths.iter().any(|s| state.matches(s)) {
                return false;
            }
            if paths.len() < self.distinct {
                let visit = if S::RETIRE {
                    Visit::Revision(Box::new(state.clone()))
                } else {
                    Visit::Exact(paths.len())
                };
                self.work.push_back((key, visit));
                paths.push(state.save());
                return true;
            }
            if self.history && matches!(slot, Entry::Vacant(_)) {
                for saved in paths {
                    state.include(saved);
                }
                if S::RETIRE {
                    self.paths.remove(&key);
                }
            }
        }
        let current = match slot {
            Entry::Vacant(v) => &v.insert((state, 0)).0,
            Entry::Occupied(v) => {
                let (current, visits) = v.into_mut();
                if !merge(current, state, visits, self.widen_after) {
                    return false;
                }
                current
            }
        };
        let visit = if S::LATEST {
            Visit::Latest
        } else {
            Visit::Revision(Box::new(current.clone()))
        };
        self.work.push_back((key, visit));
        true
    }
    /// Count a run only when the next queued path fits the guest's step budget.
    #[inline]
    pub fn pop_run(&mut self, exhausted: bool, runs: &mut u64, truncated: &mut bool) -> Option<S> {
        let (_, state) = self.pop()?;
        if exhausted {
            *truncated = true;
            return None;
        }
        *runs += 1;
        Some(state)
    }

    pub fn pop(&mut self) -> Option<(K, S)> {
        if self.steps == self.limit {
            return None;
        }
        let next = if self.reverse {
            self.work.pop_back()
        } else {
            self.work.pop_front()
        };
        let (key, visit) = next?;
        self.steps += 1;
        let state = match visit {
            Visit::Exact(i) => S::load(&self.paths[&key][i]),
            Visit::Latest => self.joined[&key].0.clone(),
            Visit::Revision(saved) => *saved,
        };
        Some((key, state))
    }
}

#[cfg(test)]
mod tests {
    use super::{Agenda, PathState};

    #[derive(Clone, Debug, PartialEq, Eq)]
    struct Bits(u8);

    impl PathState for Bits {
        type Snapshot = Self;
        const LATEST: bool = false;
        const RETIRE: bool = true;
        fn save(self) -> Self {
            self
        }
        fn load(saved: &Self) -> Self {
            saved.clone()
        }
        fn matches(&self, saved: &Self) -> bool {
            self == saved
        }
        fn include(&mut self, saved: &Self) {
            self.0 |= saved.0;
        }
        fn merge(&mut self, incoming: Self, _: bool) -> bool {
            let old = self.0;
            self.include(&incoming);
            old != self.0
        }
    }

    #[test]
    fn changed_reads_replay_exact_paths_then_only_the_join() {
        let mut q = Agenda::<Vec<u8>, Bits, ()>::new(2, true, u16::MAX, 20);
        let key = vec![1, 2];
        q.requeue(&key);
        q.push(key.clone(), Bits(1));
        q.push(key.clone(), Bits(2));
        q.push(key.clone(), Bits(1));
        q.requeue(&key);
        q.push(key.clone(), Bits(4));
        assert!(!q.paths.contains_key(&key));
        q.requeue(&key);
        q.push(key.clone(), Bits(8));
        q.requeue(&key);
        assert_eq!(q.keys(), 1);
        for bits in [1, 2, 1, 2, 7, 7, 15, 15] {
            assert_eq!(q.pop(), Some((key.clone(), Bits(bits))));
        }
        assert!(!q.pending());
        assert_eq!(q.steps(), 8);
    }

    #[test]
    #[should_panic(expected = "no reversed agenda")]
    fn order_check_rejects_a_missing_agenda() {
        super::check_order(|| (), |_, _| {});
    }

    #[test]
    #[should_panic(expected = "no reversed agenda")]
    fn order_check_rejects_an_unscoped_worker() {
        super::check_order(
            || {
                std::thread::spawn(|| Agenda::<u8, Bits, ()>::new(2, true, u16::MAX, 20))
                    .join()
                    .unwrap()
            },
            |_, _| {},
        );
    }

    #[test]
    fn alternate_order_reverses_visits_including_replays() {
        super::check_order(
            || {
                let mut q = Agenda::<u8, Bits, ()>::new(2, true, u16::MAX, 20);
                q.push(1, Bits(1));
                q.push(2, Bits(2));
                q.requeue(&2);
                std::iter::from_fn(|| q.pop().map(|(key, _)| key)).collect::<Vec<_>>()
            },
            |fifo, lifo| {
                assert_eq!(*fifo, [1, 2, 2]);
                assert_eq!(*lifo, [2, 2, 1]);
            },
        );
    }
}
