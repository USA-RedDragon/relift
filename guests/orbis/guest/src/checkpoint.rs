use std::collections::{BTreeMap, BTreeSet};
use std::path::Path;

use relift_liftcache::{BoxError, outlines, sha256};
use serde::{Deserialize, Serialize};

use crate::lift::{discover_input, discovery_input};
use crate::{Discovered, Program, Progress, Unlifted};
use relift_guest::Module;

#[derive(Serialize, Deserialize)]
struct Report {
    data_entries: usize,
    instructions: usize,
    unlifted: Vec<Unlifted>,
    library_calls: BTreeMap<u64, u64>,
    unresolved: Vec<u64>,
    jumps: BTreeMap<u64, BTreeSet<u64>>,
}

/// Discovers a module or restores its outlines and diagnostics from `path`.
/// Returns whether discovery was skipped. `tool` fingerprints the lifting code.
/// A publication error leaves the freshly discovered result usable.
pub fn discover_cached(
    p: &Program,
    ordered: bool,
    path: &Path,
    tool: &str,
    on: &mut dyn FnMut(Progress),
) -> (Discovered, bool, Option<BoxError>) {
    let (module, named, pointers) = discovery_input(p);
    let key = input_key(p, ordered, tool, &module);
    if let Some((layout, extra)) = outlines::read_checkpoint(path, &key)
        && let Ok(report) = serde_json::from_slice::<Report>(&extra)
        && let Some(library_calls) = report
            .library_calls
            .iter()
            .map(|(&pc, &slot)| Some((pc, p.import_at(slot)?.clone())))
            .collect::<Option<BTreeMap<_, _>>>()
    {
        return (
            Discovered {
                module,
                layout,
                pointers,
                data_entries: report.data_entries,
                instructions: report.instructions,
                unlifted: report.unlifted,
                library_calls,
                unresolved: report.unresolved,
                jumps: report.jumps,
            },
            true,
            None,
        );
    }
    let found = discover_input(p, ordered, module, &named, pointers, on);
    let report = Report {
        data_entries: found.data_entries,
        instructions: found.instructions,
        unlifted: found.unlifted.clone(),
        library_calls: found
            .library_calls
            .iter()
            .map(|(&pc, imp)| (pc, imp.slot))
            .collect(),
        unresolved: found.unresolved.clone(),
        jumps: found.jumps.clone(),
    };
    let error = serde_json::to_vec(&report)
        .map_err(BoxError::from)
        .and_then(|extra| outlines::write_checkpoint(path, &key, &found.layout, &extra))
        .err();
    (found, false, error)
}

pub(super) fn input_key(p: &Program, ordered: bool, tool: &str, module: &Module) -> String {
    outlines::key(
        &sha256(format!("orbis/1 {tool:?} {:?}", (p.ps5, ordered, &p.imports)).as_bytes()),
        module,
    )
}
