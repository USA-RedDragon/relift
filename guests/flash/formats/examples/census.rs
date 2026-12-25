//! Prints the census of every SWF under the given paths, one TSV row per
//! movie (embedded SWFs as their own rows), then the totals by reach.

use std::collections::BTreeMap;
use std::path::{Path, PathBuf};

use relift_flash_formats::census::{Census, Reach, census};

fn files(path: &Path, out: &mut Vec<PathBuf>) {
    if path.is_dir() {
        let mut entries: Vec<_> = std::fs::read_dir(path)
            .map(|d| d.filter_map(|e| e.ok()).map(|e| e.path()).collect())
            .unwrap_or_default();
        entries.sort();
        for e in entries {
            files(&e, out);
        }
    } else if path
        .extension()
        .is_some_and(|e| e.eq_ignore_ascii_case("swf"))
    {
        out.push(path.to_path_buf());
    }
}

struct Totals {
    movies: usize,
    refused: usize,
    by_reach: BTreeMap<(bool, Reach), usize>,
    as3_dbn: usize,
    as3: usize,
    abc_unreadable: usize,
    avm1_unreadable: usize,
    avm1_blocks: usize,
    method_bodies: usize,
}

fn row(name: &str, bytes: &[u8], t: &mut Totals, depth: usize) {
    let movie = match relift_flash_formats::parse(bytes) {
        Ok(m) => m,
        Err(e) => {
            t.refused += 1;
            println!("{name}\trefused\t{e}");
            return;
        }
    };
    t.movies += 1;
    let c: Census = census(&movie);
    let reach = c.reach();
    *t.by_reach.entry((movie.header.as3, reach)).or_default() += 1;
    if movie.header.as3 {
        t.as3 += 1;
        if c.uses.definition_by_name {
            t.as3_dbn += 1;
        }
    }
    t.abc_unreadable += c.abc_unreadable;
    t.avm1_unreadable += c.avm1_unreadable;
    t.avm1_blocks += c.avm1_blocks;
    t.method_bodies += c.method_bodies;
    println!(
        "{name}\tv{}\t{}\t{:?}\tabc={} bodies={} abc_bytes={} avm1_blocks={} actions={} avm1_bytes={} bad_abc={} bad_avm1={} unknown={} embedded={} imports={} damaged={} truncated={}\t{:?}",
        movie.header.version,
        if movie.header.as3 { "as3" } else { "avm1" },
        reach,
        c.abc_units,
        c.method_bodies,
        c.abc_code_bytes,
        c.avm1_blocks,
        c.avm1_actions,
        c.avm1_code_bytes,
        c.abc_unreadable,
        c.avm1_unreadable,
        c.avm1_unknown,
        c.embedded_swfs,
        c.imports,
        movie.damaged.len(),
        movie.truncated,
        c.uses,
    );
    if depth < 4 {
        for b in movie.binary.iter().filter(|b| b.embedded_swf().is_some()) {
            row(&format!("{name}#{}", b.id), &b.data, t, depth + 1);
        }
    }
}

fn main() {
    let mut paths = Vec::new();
    for a in std::env::args_os().skip(1) {
        files(Path::new(&a), &mut paths);
    }
    let mut t = Totals {
        movies: 0,
        refused: 0,
        by_reach: BTreeMap::new(),
        as3_dbn: 0,
        as3: 0,
        abc_unreadable: 0,
        avm1_unreadable: 0,
        avm1_blocks: 0,
        method_bodies: 0,
    };
    for p in &paths {
        let Ok(bytes) = std::fs::read(p) else {
            continue;
        };
        row(&p.display().to_string(), &bytes, &mut t, 0);
    }
    println!(
        "# files {} movies {} refused {}",
        paths.len(),
        t.movies,
        t.refused
    );
    for ((as3, reach), n) in &t.by_reach {
        println!("# {} {:?} {}", if *as3 { "as3" } else { "avm1" }, reach, n);
    }
    println!(
        "# as3 {} with getDefinitionByName {}; method bodies {}; unreadable abc {}; avm1 blocks {} unreadable {}",
        t.as3, t.as3_dbn, t.method_bodies, t.abc_unreadable, t.avm1_blocks, t.avm1_unreadable
    );
}
