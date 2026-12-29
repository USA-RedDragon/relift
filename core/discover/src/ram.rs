//! Work RAM observations and path invalidation for byte-addressed memory.
use std::collections::{HashMap, HashSet};
use std::hash::Hash;

use crate::engine::agenda::{Agenda, PathState};
use crate::word::Abs;

const GROWTH_MAX: u16 = 24;

/// Stores observed by discovery and the paths that depend on them.
#[derive(Clone, Debug, Default)]
pub struct Facts<K> {
    /// Every store.
    pub all: HashMap<u32, Abs>,
    /// Stores from interrupt handlers, which a path's own writes cannot hide.
    pub irq: HashMap<u32, Abs>,
    growth: HashMap<u32, u16>,
    readers: HashMap<u32, HashSet<K>>,
}

impl<K: Clone + Eq + Hash> Facts<K> {
    /// Join stores, register reads, then revisit the readers of each changed byte.
    #[inline]
    pub fn record<S: PathState, R>(
        &mut self,
        irq: bool,
        stores: &[(u32, Abs)],
        reads: &[u32],
        start: &K,
        agenda: &mut Agenda<K, S, R>,
    ) {
        if stores.is_empty() && reads.is_empty() {
            return;
        }
        let mut dirty = Vec::new();
        for (a, v) in stores {
            let maps: &mut [&mut HashMap<u32, Abs>] = if irq {
                &mut [&mut self.all, &mut self.irq]
            } else {
                &mut [&mut self.all]
            };
            for m in maps.iter_mut() {
                let previous = m.get(a);
                let next = previous.map_or_else(|| v.clone(), |old| old.join(v));
                if previous == Some(&next) {
                    continue;
                }
                let n = self.growth.entry(*a).or_default();
                *n = n.saturating_add(1);
                m.insert(*a, if *n > GROWTH_MAX { Abs::T } else { next });
                dirty.push(*a);
            }
        }
        for a in reads {
            self.readers.entry(*a).or_default().insert(start.clone());
        }
        dirty.sort_unstable();
        dirty.dedup();
        for a in dirty {
            if let Some(keys) = self.readers.get(&a) {
                for key in keys {
                    agenda.requeue(key);
                }
            }
        }
    }
}
