//! The hot list of a build (the setting `build.hot`): the guest functions
//! that take most of a game's time, emitted together in shards of their
//! own (`hotNNNN.c`, [`relift_emit::emit_reusing_grouped`]) so that a hot callee
//! sits in the translation unit of its hot caller and the compiler can
//! inline it, wherever their entries lie. With `build.profile-scope` =
//! `hot`, only those shards (and the runtime) are instrumented or compiled
//! with the profile, so a profile build compiles a few files, not all.
//!
//! The list is a text file, one function per line: its lifted C name (as
//! a profiler names it) or `<module>+0x<offset>`, with an optional weight
//! after it (default 1); `#` starts a comment. Or it is a merged profile
//! (`.profdata`): each lifted function weighs the sum of its counters, and
//! the heaviest that together make `build.hot-cover` of a module's weight
//! are hot.

use std::collections::{BTreeMap, BTreeSet};
use std::path::Path;

use crate::import::BoxError;
use crate::settings::Settings;

/// C bytes per guest byte of lifted AArch64, to size a group of functions
/// against the shard budget before their C exists.
const C_PER_GUEST_BYTE: u64 = 100;

/// The hot functions of a build, by name or by module offset, with their
/// weights.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct HotList {
    by_name: BTreeMap<String, u64>,
    by_offset: BTreeMap<(String, u64), u64>,
    /// The share of a module's weight the hot functions make, when the list
    /// came from a profile; `None` takes every listed function.
    cover: Option<f64>,
}

/// One function of a module as [`HotList::groups`] sees it.
pub struct Candidate<'a> {
    /// Its entry.
    pub entry: u64,
    /// Its lifted C name.
    pub name: &'a str,
    /// Its size in guest bytes.
    pub span: u64,
    /// The entries it calls directly.
    pub calls: Vec<u64>,
}

impl HotList {
    /// The hot list of `settings` (`build.hot`), or `None` without one.
    ///
    /// # Errors
    ///
    /// The file cannot be read, is a raw profile, or `llvm-profdata` fails
    /// on it.
    pub fn load(settings: &Settings) -> Result<Option<HotList>, BoxError> {
        let path = &settings.build.hot;
        if path.as_os_str().is_empty() {
            return Ok(None);
        }
        let bytes =
            std::fs::read(path).map_err(|e| format!("build.hot {}: {e}", path.display()))?;
        match crate::pgo::kind(&bytes) {
            Some(crate::pgo::Kind::Raw) => Err(format!(
                "build.hot {}: a raw profile; merge it first (llvm-profdata merge -o FILE.profdata {})",
                path.display(),
                path.display()
            )
            .into()),
            Some(crate::pgo::Kind::Indexed) => {
                let text = crate::pgo::show_counts(settings, path)?;
                Ok(Some(HotList::from_profile(&text, settings.build.hot_cover)))
            }
            None => Ok(Some(HotList::from_text(&String::from_utf8_lossy(&bytes)))),
        }
    }

    /// The list of a text file.
    #[must_use]
    pub fn from_text(text: &str) -> HotList {
        let mut h = HotList::default();
        for line in text.lines() {
            let line = line.split('#').next().unwrap_or("").trim();
            let mut words = line.split_whitespace();
            let Some(what) = words.next() else { continue };
            let weight = words.next().and_then(|w| w.parse().ok()).unwrap_or(1);
            match what.rsplit_once("+0x") {
                Some((module, off)) if !module.is_empty() => {
                    if let Ok(off) = u64::from_str_radix(off, 16) {
                        h.by_offset.insert((module.to_string(), off), weight);
                    }
                }
                _ => {
                    h.by_name.insert(mangled(what), weight);
                }
            }
        }
        h
    }

    /// The list of `llvm-profdata show --all-functions --counts` output:
    /// each function weighs the sum of its counters.
    #[must_use]
    pub fn from_profile(text: &str, cover: f64) -> HotList {
        let mut h = HotList {
            cover: Some(cover.clamp(0.0, 1.0)),
            ..HotList::default()
        };
        let mut name: Option<String> = None;
        for line in text.lines() {
            if let Some(n) = line.strip_prefix("  ").and_then(|l| l.strip_suffix(':'))
                && !n.starts_with(' ')
            {
                let n = n.rsplit_once(':').map_or(n, |(_, b)| b);
                name = Some(n.to_string());
                continue;
            }
            let Some(n) = &name else { continue };
            if let Some(list) = line.trim().strip_prefix("Block counts: [") {
                let sum: u64 = list
                    .trim_end_matches(']')
                    .split(',')
                    .filter_map(|c| c.trim().parse::<u64>().ok())
                    .sum();
                *h.by_name.entry(n.clone()).or_default() += sum;
            } else if let Some(c) = line.trim().strip_prefix("Function count: ") {
                *h.by_name.entry(n.clone()).or_default() += c.trim().parse::<u64>().unwrap_or(0);
            }
        }
        h.by_name.retain(|_, w| *w > 0);
        h
    }

    /// The hot functions of `module` among `fns`, with their weights.
    fn hot_of(&self, module: &str, base: u64, fns: &[Candidate<'_>]) -> BTreeMap<u64, u64> {
        let mut seen = BTreeSet::new();
        let mut ambiguous = BTreeSet::new();
        for f in fns {
            if self.by_name.contains_key(f.name) && !seen.insert(f.name) {
                ambiguous.insert(f.name);
            }
        }
        let mut w: Vec<(u64, u64)> = fns
            .iter()
            .filter_map(|f| {
                let by_name = self
                    .by_name
                    .get(f.name)
                    .copied()
                    .filter(|_| !ambiguous.contains(f.name));
                let by_off = self
                    .by_offset
                    .get(&(module.to_string(), f.entry.wrapping_sub(base)))
                    .copied();
                by_name.or(by_off).map(|w| (f.entry, w))
            })
            .collect();
        if let Some(cover) = self.cover {
            w.sort_by(|a, b| b.1.cmp(&a.1).then(a.0.cmp(&b.0)));
            let total: u64 = w.iter().map(|x| x.1).sum();
            let want = (total as f64 * cover).ceil() as u64;
            let mut sum = 0;
            let mut n = 0;
            while n < w.len() && (sum < want || n == 0) {
                sum += w[n].1;
                n += 1;
            }
            w.truncate(n);
        }
        w.into_iter().collect()
    }

    /// The hot groups of module `module` (based at `base`) for
    /// [`relift_emit::emit_reusing_grouped`]: its hot functions, clustered along
    /// their direct calls (heaviest pair first) while a cluster's C stays
    /// within `budget` bytes, then the clusters packed in order of weight
    /// into groups of at most `budget`.
    #[must_use]
    pub fn groups(
        &self,
        module: &str,
        base: u64,
        fns: &[Candidate<'_>],
        budget: usize,
    ) -> Vec<Vec<u64>> {
        let hot = self.hot_of(module, base, fns);
        if hot.is_empty() {
            return Vec::new();
        }
        let size: BTreeMap<u64, u64> = fns
            .iter()
            .filter(|f| hot.contains_key(&f.entry))
            .map(|f| (f.entry, f.span.max(4) * C_PER_GUEST_BYTE))
            .collect();
        let budget = budget.max(1) as u64;
        let mut edges: Vec<(u64, u64, u64)> = Vec::new();
        for f in fns.iter().filter(|f| hot.contains_key(&f.entry)) {
            let mut seen = BTreeSet::new();
            for &t in &f.calls {
                if t != f.entry && hot.contains_key(&t) && seen.insert(t) {
                    edges.push((hot[&f.entry].min(hot[&t]), f.entry, t));
                }
            }
        }
        edges.sort_by(|a, b| b.0.cmp(&a.0).then(a.1.cmp(&b.1)).then(a.2.cmp(&b.2)));
        let entries: Vec<u64> = hot.keys().copied().collect();
        let index: BTreeMap<u64, usize> =
            entries.iter().enumerate().map(|(k, &e)| (e, k)).collect();
        let mut parent: Vec<usize> = (0..entries.len()).collect();
        let mut bytes: Vec<u64> = entries.iter().map(|e| size[e]).collect();
        let find = |parent: &mut Vec<usize>, mut k: usize| {
            while parent[k] != k {
                parent[k] = parent[parent[k]];
                k = parent[k];
            }
            k
        };
        for (_, a, b) in edges {
            let (ra, rb) = (find(&mut parent, index[&a]), find(&mut parent, index[&b]));
            if ra != rb && bytes[ra] + bytes[rb] <= budget {
                let (lo, hi) = (ra.min(rb), ra.max(rb));
                parent[hi] = lo;
                bytes[lo] += bytes[hi];
            }
        }
        let mut clusters: BTreeMap<usize, (u64, Vec<u64>)> = BTreeMap::new();
        for (k, &e) in entries.iter().enumerate() {
            let r = find(&mut parent, k);
            let c = clusters.entry(r).or_default();
            c.0 += hot[&e];
            c.1.push(e);
        }
        let mut clusters: Vec<(u64, u64, Vec<u64>)> = clusters
            .into_iter()
            .map(|(r, (w, es))| (w, bytes[r], es))
            .collect();
        clusters.sort_by(|a, b| b.0.cmp(&a.0).then(a.2[0].cmp(&b.2[0])));
        let mut groups: Vec<(u64, Vec<u64>)> = Vec::new();
        for (_, b, es) in clusters {
            match groups.last_mut() {
                Some((gb, g)) if *gb + b <= budget => {
                    *gb += b;
                    g.extend(es);
                }
                _ => groups.push((b, es)),
            }
        }
        groups
            .into_iter()
            .map(|(_, mut g)| {
                g.sort_unstable();
                g
            })
            .collect()
    }
}

/// Remangle a simple qualified name from a profiler, leaving raw names alone.
fn mangled(name: &str) -> String {
    let parts: Vec<_> = name.split("::").collect();
    let ident = |s: &&str| {
        !s.is_empty()
            && !s.as_bytes()[0].is_ascii_digit()
            && s.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'_')
    };
    if parts.len() < 2 || !parts.iter().all(ident) {
        return name.to_owned();
    }
    let mut out = String::from("_ZN");
    for p in parts {
        out.push_str(&format!("{}{p}", p.len()));
    }
    out.push('E');
    out
}

/// Whether the lifted C file `src` is a hot shard ([`HotList::groups`]).
#[must_use]
pub fn is_hot_shard(src: &Path) -> bool {
    src.file_name()
        .and_then(|n| n.to_str())
        .is_some_and(|n| n.starts_with("hot") && n.ends_with(".c"))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn cand(entry: u64, name: &str, calls: &[u64]) -> Candidate<'static> {
        Candidate {
            entry,
            name: Box::leak(name.to_string().into_boxed_str()),
            span: 0x40,
            calls: calls.to_vec(),
        }
    }

    #[test]
    fn a_text_list_names_functions_by_name_or_offset() {
        let h = HotList::from_text("# hot\nF_main_100 7\nmain+0x40\n\nsdk+0x1000 # lib\n");
        let fns = [
            cand(0x100, "F_main_100", &[]),
            cand(0x1040, "F_main_1040", &[]),
            cand(0x1080, "x", &[]),
        ];
        assert_eq!(
            h.hot_of("main", 0x1000, &fns),
            BTreeMap::from([(0x100, 7), (0x1040, 1)])
        );
        assert_eq!(h.hot_of("sdk", 0x1000, &fns), BTreeMap::from([(0x100, 7)]));
    }

    #[test]
    fn a_profile_keeps_the_heaviest_functions_that_make_the_cover() {
        let text = "Counters:\n  F_a:\n    Hash: 0x1\n    Counters: 2\n    Function count: 10\n    Block counts: [80]\n  shard0000.c:F_b:\n    Hash: 0x2\n    Counters: 1\n    Function count: 9\n  F_c:\n    Hash: 0x3\n    Counters: 1\n    Function count: 1\n  F_d:\n    Function count: 0\nInstrumentation level: Front-end\n";
        let h = HotList::from_profile(text, 0.95);
        let fns = [
            cand(1, "F_a", &[]),
            cand(2, "F_b", &[]),
            cand(3, "F_c", &[]),
            cand(4, "F_d", &[]),
        ];
        assert_eq!(h.hot_of("m", 0, &fns), BTreeMap::from([(1, 90), (2, 9)]));
    }

    #[test]
    fn callers_and_callees_share_a_group_within_the_budget() {
        let h = HotList::from_text("A 100\nB 90\nC 80\nD 5\n");
        let fns = [
            cand(0x10, "A", &[0x30]),
            cand(0x20, "B", &[]),
            cand(0x30, "C", &[]),
            cand(0x40, "D", &[0x20]),
        ];
        let one = 0x40 * C_PER_GUEST_BYTE as usize;
        assert_eq!(
            h.groups("m", 0, &fns, 2 * one),
            [vec![0x10, 0x30], vec![0x20, 0x40]]
        );
        assert_eq!(
            h.groups("m", 0, &fns, 4 * one),
            [vec![0x10, 0x20, 0x30, 0x40]]
        );
        assert_eq!(
            h.groups("m", 0, &fns, 1),
            [vec![0x10], vec![0x20], vec![0x30], vec![0x40]]
        );
    }
}
