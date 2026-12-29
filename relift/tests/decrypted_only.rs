//! The decrypted-only policy, held by names and by behavior and not by a
//! ban on crates: relift reads and ships decrypted Switch inputs only.
//!
//! No workspace source handles key files, title keys, tickets or the NCA,
//! BKTR and ticket structures. Crypto crates are allowed in the graph where
//! a charter row states why (guest crypto instructions, SDK `nn::crypto`
//! replacements, save data hashing), so this is a scan of what the sources
//! say. The refusal tests are `encrypted_inputs_are_refused` and
//! `an_encrypted_header_is_refused_without_a_key` in
//! `guests/switch/formats/tests/import.rs` and
//! `import_refuses_encrypted_dumps_pointing_to_a_separate_tool` in
//! `relift/tests/cli.rs`.
//!
//! Every forbidden word is built from split literals, so this file never
//! spells one, and a planted fixture is built at run time.

#[allow(dead_code, reason = "each test binary uses part of the shared readers")]
mod support;

use std::path::{Path, PathBuf};

use support::{code_only, members, read, rs_files_under};

/// Strings that no source may hold, matched without regard to case in the
/// whole file, comments included: key files and key material names.
fn forbidden_strings() -> Vec<String> {
    vec![
        ["prod", ".keys"].concat(),
        ["dev", ".keys"].concat(),
        ["title", ".keys"].concat(),
        ["console", ".keys"].concat(),
        ["title", "key"].concat(),
        ["title", "_key"].concat(),
        ["header", "_key"].concat(),
        ["key_area", "_key"].concat(),
        ["title", "kek"].concat(),
        ["e", "ticket"].concat(),
        ["master", "_key"].concat(),
    ]
}

/// Identifier parts that no code may hold: the ticket and BKTR structures.
/// Matched inside a lower-cased identifier.
fn forbidden_parts() -> Vec<String> {
    vec![
        ["tick", "et"].concat(),
        ["bk", "tr"].concat(),
        ["nca", "header"].concat(),
        ["nca", "_header"].concat(),
        ["rights", "id"].concat(),
        ["rights", "_id"].concat(),
    ]
}

/// Whole identifiers that no code may hold: the NCA module and type names.
fn forbidden_identifiers() -> Vec<String> {
    vec![["n", "ca"].concat(), ["N", "ca"].concat()]
}

/// Entries of the scan that are allowed to hold a forbidden word, as
/// `(path from the workspace root, word)`; each needs a written reason here.
///
/// - `gpus/sm53/src/field.rs`, the word in tickets: the Maxwell special
///   register `SR_ORDERING_TICKET`, a GPU register name in the generated
///   operand table, which has nothing to do with Switch tickets.
/// - The exact Vita symbol below is an exported NID name in generated data,
///   not key material.
const ALLOWED: &[(&str, &str)] = &[("gpus/sm53/src/field.rs", "ticket")];

const VITA_NID_PATH: &str = "guests/vita/nids/src/generated.rs";
const VITA_NID_LITERAL: &str = concat!("\"sceLsdbGetStitle", "KeyForLanguage\"");

/// CIA tickets are only located by size and envelope type. The parser reads
/// the eight-byte title ID at 0x9C in the body, and no other body field.
const CIA_TITLE_READS: &[&str] = &[
    "let ticket_size = usize::try_from(u32::from_le_bytes(field(header, 0xC)?))?;",
    "let ticket = section(bytes, &mut at, ticket_size)?;",
    "let ticket = metadata(ticket)?;",
    "if field::<8>(ticket, 0x9C)? != field::<8>(tmd, 0x4C)? {",
];
const CIA_TITLE_FIXTURE: &[&str] = &[
    "let ticket_at = 0x2040;",
    "for start in [ticket_at, tmd_at] {",
    "let ticket_title = ticket_at + 0x140 + 0x9C;",
    "cia[ticket_title..ticket_title + 8].copy_from_slice(&title);",
    "cia[ticket_title] ^= 1;",
    "cia[ticket_title] ^= 1;",
];
const CIA_PARSER: &str = "guests/3ds/stage/src/cia.rs";
const CIA_TESTS: &str = "guests/3ds/stage/src/lib.rs";

fn scan_cia_code(code: &str, relative: Option<&Path>) -> String {
    let known = match relative {
        Some(path) if path == Path::new(CIA_PARSER) => CIA_TITLE_READS,
        Some(path) if path == Path::new(CIA_TESTS) => CIA_TITLE_FIXTURE,
        _ => return code.to_owned(),
    };
    let mut unmatched = known.to_vec();
    code.lines()
        .map(|line| {
            if let Some(at) = unmatched.iter().position(|known| *known == line.trim()) {
                unmatched.swap_remove(at);
                ""
            } else {
                line
            }
        })
        .collect::<Vec<_>>()
        .join("\n")
}

fn is_allowed(path: &Path, word: &str) -> bool {
    let shown = path.to_string_lossy().replace('\\', "/");
    ALLOWED
        .iter()
        .any(|(suffix, w)| shown.ends_with(suffix) && *w == word)
}

/// Every finding in the `.rs` files under `dir`, as `path: word`.
fn scan(root: &Path, dir: &Path) -> (usize, Vec<String>) {
    let strings = forbidden_strings();
    let parts = forbidden_parts();
    let idents = forbidden_identifiers();
    let files = rs_files_under(dir);
    let mut found = Vec::new();
    for path in &files {
        let relative = path.strip_prefix(root).ok();
        let source = read(path);
        let lower = if relative == Some(Path::new(VITA_NID_PATH)) {
            source
                .replace(VITA_NID_LITERAL, "\"\"")
                .to_ascii_lowercase()
        } else {
            source.to_ascii_lowercase()
        };
        for word in &strings {
            if lower.contains(word.as_str()) && !is_allowed(path, word) {
                found.push(format!("{}: {word}", path.display()));
            }
        }
        let code = scan_cia_code(&code_only(&source), relative);
        for ident in code.split(|c: char| !(c.is_alphanumeric() || c == '_')) {
            let low = ident.to_ascii_lowercase();
            for part in &parts {
                if low.contains(part.as_str()) && !is_allowed(path, part) {
                    found.push(format!("{}: {ident}", path.display()));
                }
            }
            if idents.iter().any(|i| i == ident) && !is_allowed(path, ident) {
                found.push(format!("{}: {ident}", path.display()));
            }
        }
    }
    found.sort();
    found.dedup();
    (files.len(), found)
}

fn scratch(name: &str) -> PathBuf {
    let d = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join(name);
    let _ = std::fs::remove_dir_all(&d);
    std::fs::create_dir_all(&d).expect("scratch dir");
    d
}

#[test]
fn no_workspace_source_handles_key_material() {
    let mut walked = 0usize;
    let mut found = Vec::new();
    let root = std::fs::canonicalize(support::ROOT).expect("workspace root");
    for member in members() {
        let (n, f) = scan(&root, &member.dir);
        walked += n;
        found.extend(f);
    }
    assert!(
        walked >= 15,
        "control: the scan read {walked} files, too few"
    );
    assert!(
        found.is_empty(),
        "relift reads decrypted dumps only; these sources name keys, tickets or NCA structures:\n{}",
        found.join("\n")
    );
}

/// The scan finds a planted word of each kind, in a fixture built at run
/// time, and finds nothing in a clean one, so a zero above is not vacuous.
#[test]
fn the_scan_finds_planted_words() {
    let d = scratch("decrypted-only-planted");
    let key_file = format!("let f = \"{}\";\n", forbidden_strings()[0]);
    let upper = format!("// {}\n", forbidden_strings()[4].to_ascii_uppercase());
    let part = format!("struct My{}Reader;\n", forbidden_parts()[0]);
    let ident = format!("mod {};\n", forbidden_identifiers()[0]);
    for (name, text) in [
        ("string.rs", &key_file),
        ("comment.rs", &upper),
        ("part.rs", &part),
        ("ident.rs", &ident),
    ] {
        relift_cache::write_if_changed(&d.join(name), text.as_bytes()).expect("fixture writes");
    }
    let (n, found) = scan(&d, &d);
    assert_eq!(n, 4);
    assert_eq!(found.len(), 4, "{found:?}");
    for name in ["string.rs", "comment.rs", "part.rs", "ident.rs"] {
        assert!(found.iter().any(|f| f.contains(name)), "{name}: {found:?}");
    }

    let clean = scratch("decrypted-only-clean");
    relift_cache::write_if_changed(
        &clean.join("ok.rs"),
        b"fn hash(a: &[u8]) -> u8 { a.len() as u8 }\nconst MAGIC: &[u8] = b\"PFS0\";\n",
    )
    .expect("fixture writes");
    let (n, found) = scan(&clean, &clean);
    assert_eq!((n, found.len()), (1, 0), "{found:?}");
}

/// Every row of the allow list names a file that exists.
#[test]
fn the_allow_list_names_real_files() {
    let root = Path::new(env!("CARGO_MANIFEST_DIR")).join("..");
    assert!(root.join(VITA_NID_PATH).is_file());
    for (suffix, _) in ALLOWED {
        assert!(
            root.join(suffix).exists()
                || members()
                    .iter()
                    .any(|m| m.dir.join(suffix).exists() || Path::new(suffix).exists()),
            "ALLOWED names {suffix}, which does not exist; strike the row"
        );
    }
}

#[test]
fn cia_envelope_only_reads_its_type() {
    let root = Path::new(support::ROOT);
    let parser = code_only(&read(&root.join(CIA_PARSER)));
    let (_, body) = parser
        .split_once("\nfn metadata(")
        .expect("metadata reader");
    let (body, _) = body.split_once("\n}\n").expect("end of metadata reader");
    assert_eq!(
        body.split_whitespace().collect::<Vec<_>>().join(" "),
        "bytes: &[u8]) -> Result<&[u8], BoxError> { \
         let start = match u32::from_be_bytes(field(bytes, 0)?) { \
         0x0001_0000 | 0x0001_0003 => 0x240, 0x0001_0001 | 0x0001_0004 => 0x140, \
         0x0001_0002 | 0x0001_0005 => 0x80, _ => return Err( .into()), }; \
         bytes .get(start..) .ok_or_else(|| .into())"
    );
}

#[test]
fn cia_exception_rejects_other_fields_and_files() {
    let root = scratch("decrypted-only-cia");
    let cia = root.join(CIA_PARSER);
    std::fs::create_dir_all(cia.parent().expect("CIA parent")).expect("fixture directory");
    let audited = CIA_TITLE_READS.join("\n");
    relift_cache::write_if_changed(&cia, audited.as_bytes()).expect("fixture writes");
    assert_eq!(scan(&root, &root), (1, Vec::new()));

    let new_read = "let another = field::<1>(ticket, 0xA4)?;";
    let changed = format!("{audited}\n{new_read}");
    relift_cache::write_if_changed(&cia, changed.as_bytes()).expect("fixture writes");
    let (_, found) = scan(&root, &root);
    assert_eq!(found, [format!("{}: ticket", cia.display())]);

    relift_cache::write_if_changed(&cia, audited.as_bytes()).expect("fixture writes");
    let unrelated = cia.with_file_name("other.rs");
    relift_cache::write_if_changed(&unrelated, CIA_TITLE_READS[2].as_bytes())
        .expect("fixture writes");
    let (_, found) = scan(&root, &root);
    assert_eq!(found, [format!("{}: ticket", unrelated.display())]);
}

#[test]
fn only_the_exact_vita_nid_is_allowed_at_its_generated_path() {
    let root = scratch("decrypted-only-vita-nid");
    let generated = root.join(VITA_NID_PATH);
    std::fs::create_dir_all(generated.parent().expect("generated parent")).expect("fixture dir");
    relift_cache::write_if_changed(&generated, VITA_NID_LITERAL.as_bytes())
        .expect("fixture writes");
    assert_eq!(scan(&root, &root), (1, Vec::new()));

    let other = root.join("other.rs");
    relift_cache::write_if_changed(&other, VITA_NID_LITERAL.as_bytes()).expect("fixture writes");
    let lookalike = VITA_NID_LITERAL.replacen('"', "\"other", 1);
    let both = format!("{VITA_NID_LITERAL}\n{lookalike}");
    relift_cache::write_if_changed(&generated, both.as_bytes()).expect("fixture writes");
    let (n, found) = scan(&root, &root);
    assert_eq!(n, 2);
    assert_eq!(found.len(), 2, "{found:?}");
    assert!(found.iter().any(|item| item.contains("other.rs")));
    assert!(found.iter().any(|item| item.contains("generated.rs")));
}
