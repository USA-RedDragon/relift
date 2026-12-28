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
    widen_after: u16,
    limit: u64,
    steps: u64,
}

impl<K: Copy + Eq + Hash, S: PathState, R> Agenda<K, S, R> {
    pub fn new(distinct: usize, history: bool, widen_after: u16, limit: u64) -> Self {
        Self {
            paths: HashMap::new(),
            joined: HashMap::new(),
            work: VecDeque::new(),
            deferred: Vec::new(),
            distinct,
            history,
            widen_after,
            limit,
            steps: 0,
        }
    }
    pub fn seen(&self, key: K) -> bool {
        self.paths.contains_key(&key) || self.joined.contains_key(&key)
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
        let slot = self.joined.entry(key);
        if self.distinct != 0 && (S::LATEST || matches!(slot, Entry::Vacant(_))) {
            let paths = self.paths.entry(key).or_default();
            if paths.iter().any(|s| state.matches(s)) {
                return false;
            }
            if paths.len() < self.distinct {
                self.work.push_back((key, Visit::Exact(paths.len())));
                paths.push(state.save());
                return true;
            }
            if self.history && matches!(slot, Entry::Vacant(_)) {
                for saved in paths {
                    state.include(saved);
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
    pub fn pop(&mut self) -> Option<(K, S)> {
        if self.steps == self.limit {
            return None;
        }
        let (key, visit) = self.work.pop_front()?;
        self.steps += 1;
        let state = match visit {
            Visit::Exact(i) => S::load(&self.paths[&key][i]),
            Visit::Latest => self.joined[&key].0.clone(),
            Visit::Revision(saved) => *saved,
        };
        Some((key, state))
    }
}
