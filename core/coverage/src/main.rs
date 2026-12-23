//! Prints the Markdown of `docs/reference/coverage.md` and of the README's
//! guest table, with the status of every spec entry derived from relift's
//! code, or checks the coverage.
//!
//! ```text
//! relift-coverage summary          the counts per guest and table
//! relift-coverage plan             the plan inputs per guest
//! relift-coverage suites           the conformance suites of every guest
//! relift-coverage guest <name>     one guest's tables: source, counts per group
//! relift-coverage entries <name>   one guest's entries with status, file and note
//! relift-coverage guests [--text]  the README's guest table (Markdown, or plain text)
//! relift-coverage areas            every shown guest's measured areas as TSV: guest, area, have, total, share
//! relift-coverage bars             write the README's progress-bar SVGs
//! relift-coverage status           every entry as TSV: guest, table, id, status, file
//! relift-coverage check            every rule the coverage breaks; exit 1 if any
//! ```
//!
//! It finds the repository from the working directory.

use std::process::ExitCode;

use relift_coverage::scan::Sources;

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let Some(root) = std::env::current_dir()
        .ok()
        .and_then(|d| relift_coverage::find_root(&d))
    else {
        eprintln!("relift-coverage: no docs/coverage at or above the working directory");
        return ExitCode::from(1);
    };
    let usage = "usage: relift-coverage summary | plan | suites | guest <name> | entries <name> | guests [--text] | areas | bars | status | check";
    let args: Vec<&str> = args.iter().map(String::as_str).collect();
    if args.as_slice() == ["check"] {
        let mut problems = relift_coverage::check(&root);
        let (gs, _) = relift_coverage::load(&root);
        let sources = Sources::read(&root);
        let report = relift_coverage::derive_all(&gs, &sources);
        match relift_coverage::guests::bars(&root, &sources, &report) {
            Ok(bars) => problems.extend(relift_coverage::guests::bar_problems(&root, &bars)),
            Err(e) => problems.push(e),
        }
        match relift_coverage::guests::area_problems(&root, &sources, &report) {
            Ok(list) => problems.extend(list),
            Err(e) => problems.push(e),
        }
        for p in &problems {
            eprintln!("{p}");
        }
        if problems.is_empty() {
            return ExitCode::SUCCESS;
        }
        eprintln!(
            "relift-coverage: {} problems (docs/coverage/README.md says how to fix each)",
            problems.len()
        );
        return ExitCode::from(1);
    }
    let (guests, _) = relift_coverage::load(&root);
    if args.as_slice() == ["suites"] {
        print!("{}", relift_coverage::suites(&guests));
        return ExitCode::SUCCESS;
    }
    let sources = Sources::read(&root);
    let report = relift_coverage::derive_all(&guests, &sources);
    let one = |name: &str, f: fn(&str, &[relift_coverage::Derived<'_>]) -> String| match report
        .guest(name)
    {
        Some((_, tables)) => {
            print!("{}", f(name, tables));
            ExitCode::SUCCESS
        }
        None => {
            eprintln!("relift-coverage: no guest {name} under docs/coverage");
            ExitCode::from(1)
        }
    };
    match args.as_slice() {
        ["summary"] => {
            let planned = relift_coverage::guests::planned(&root).unwrap_or_default();
            print!("{}", relift_coverage::summary(&report, &planned));
            ExitCode::SUCCESS
        }
        ["plan"] => {
            print!("{}", relift_coverage::plan(&report));
            ExitCode::SUCCESS
        }
        ["guest", name] => one(name, relift_coverage::guest_page),
        ["entries", name] => one(name, relift_coverage::entries),
        ["guests"] => match relift_coverage::guests(&root, &sources, &report, true) {
            Ok(text) => {
                print!("{text}");
                ExitCode::SUCCESS
            }
            Err(e) => {
                eprintln!("relift-coverage: {e}");
                ExitCode::from(1)
            }
        },
        ["guests", "--text"] => match relift_coverage::guests(&root, &sources, &report, false) {
            Ok(text) => {
                print!("{text}");
                ExitCode::SUCCESS
            }
            Err(e) => {
                eprintln!("relift-coverage: {e}");
                ExitCode::from(1)
            }
        },
        ["areas"] => match relift_coverage::guests::areas(&root, &sources, &report) {
            Ok(list) => {
                for (id, areas) in list {
                    for a in &areas {
                        println!(
                            "{id}\t{}\t{}\t{}\t{:.4}",
                            a.name,
                            a.have,
                            a.total,
                            a.fraction()
                        );
                    }
                }
                ExitCode::SUCCESS
            }
            Err(e) => {
                eprintln!("relift-coverage: {e}");
                ExitCode::from(1)
            }
        },
        ["bars"] => {
            let bars = match relift_coverage::guests::bars(&root, &sources, &report) {
                Ok(bars) => bars,
                Err(e) => {
                    eprintln!("relift-coverage: {e}");
                    return ExitCode::from(1);
                }
            };
            let bad = relift_coverage::guests::bar_id_problems(&bars);
            if !bad.is_empty() {
                for p in &bad {
                    eprintln!("relift-coverage: {p}");
                }
                return ExitCode::from(1);
            }
            for (rel, svg) in bars {
                let path = root.join(&rel);
                if let Some(dir) = path.parent()
                    && let Err(e) = std::fs::create_dir_all(dir)
                {
                    eprintln!("relift-coverage: {rel}: {e}");
                    return ExitCode::from(1);
                }
                if let Err(e) = relift_cache::write_if_changed(&path, svg.as_bytes()) {
                    eprintln!("relift-coverage: {rel}: {e}");
                    return ExitCode::from(1);
                }
            }
            ExitCode::SUCCESS
        }
        ["status"] => {
            for (g, tables) in &report.guests {
                for t in tables {
                    for r in &t.rows {
                        println!(
                            "{}\t{}\t{}\t{}\t{}",
                            g.name,
                            t.table.name,
                            r.entry.id,
                            r.status.word(),
                            r.file.as_deref().unwrap_or("")
                        );
                    }
                }
            }
            ExitCode::SUCCESS
        }
        _ => {
            eprintln!("{usage}");
            ExitCode::from(2)
        }
    }
}
