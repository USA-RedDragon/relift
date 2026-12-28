//! Partition a register's values by the successor of a conditional transfer.

use std::collections::BTreeMap;

/// Inclusive intervals grouped by successor address.
pub type Ranges = BTreeMap<u64, Vec<(u64, u64)>>;

/// Probe the endpoints and each constant and its neighbors. Reject unknown
/// destinations, gaps with disagreeing endpoints and single-sided splits.
pub fn partition(
    constants: &[u64],
    mask: u64,
    side_of: impl Fn(u64) -> Option<u64>,
) -> Option<Ranges> {
    let mut points = vec![0, mask];
    for c in constants {
        let c = c & mask;
        points.extend([c.wrapping_sub(1) & mask, c, (c + 1) & mask]);
    }
    points.sort_unstable();
    points.dedup();
    let outcomes = points
        .iter()
        .copied()
        .map(side_of)
        .collect::<Option<Vec<_>>>()?;
    let mut ranges = Ranges::new();
    for (i, &point) in points.iter().enumerate() {
        let side = ranges.entry(outcomes[i]).or_default();
        side.push((point, point));
        if i + 1 < points.len() && points[i + 1] > point + 1 {
            if outcomes[i] != outcomes[i + 1] {
                return None;
            }
            side.push((point + 1, points[i + 1] - 1));
        }
    }
    (ranges.len() >= 2).then_some(ranges)
}
