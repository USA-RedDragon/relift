//! Reader for the machine-readable notice records in the docgen page.

#[derive(Debug, PartialEq, Eq)]
pub(crate) struct Notice<'a> {
    pub id: &'a str,
    pub name: &'a str,
    pub version: &'a str,
    pub spdx: &'a str,
    pub source: &'a str,
    pub artifacts: &'a str,
    pub text: &'a str,
}

const START: &str = "<!-- relift:component ";
const END: &str = "<!-- relift:end-component ";
const CARGO_IDENTITIES: &str = "<!-- relift:cargo-identities-v1 ";
const ORIGINAL: &str = "<!-- relift:original ";
const RUST_TEXT: &str = "<!-- relift:rust-text ";

// These packaging annotations describe the archive's original bytes. The UI
// reads the display frame, not the archive. Package CI verifies the annotations.
fn packaging_annotation(line: &str, prefix: &str) -> bool {
    line.strip_prefix(prefix)
        .and_then(|rest| rest.strip_suffix(" -->"))
        .is_some_and(|fields| !fields.is_empty() && !fields.contains('<'))
}
const TITLE: &str = "# Third-party licenses\n";
const DOCGEN_OPEN: &str = "<!-- docgen:output exec=\"scripts/licenses/render.sh\" code=false -->";
const DOCGEN_CLOSE: &str = "<!-- /docgen:output -->";

pub(crate) fn split_document(document: &str) -> Result<(Vec<Notice<'_>>, &str), String> {
    if document.len() >= 16 * 1024 * 1024 {
        return Err("notice page exceeds its size limit".into());
    }
    let wrapped = document.starts_with(TITLE);
    let mut lines = Lines(if wrapped {
        docgen_body(document)?
    } else {
        document
    });
    let mut notices = Vec::new();
    let mut ids = std::collections::HashSet::new();
    while !lines.0.is_empty() {
        let raw = lines.0;
        let line = lines.next().unwrap();
        if let Some(marker) = line.strip_prefix(START) {
            let frame = Frame::parse(marker, "component")?;
            if !ids.insert(frame.id) {
                return Err(format!("duplicate notice ID {}", frame.id));
            }
            notices.push(read_notice(&mut lines, frame)?);
        } else if line.starts_with("## ") {
            validate_inventory_boundaries(raw)?;
            if wrapped && notices.is_empty() {
                return Err("docgen notice page has no components".into());
            }
            return Ok((notices, raw));
        } else if !line.is_empty() && !packaging_annotation(line, ORIGINAL) {
            return Err(format!("unexpected line in notice component list: {line}"));
        }
    }
    if wrapped && notices.is_empty() {
        return Err("docgen notice page has no components".into());
    }
    Ok((notices, ""))
}

fn docgen_body(document: &str) -> Result<&str, String> {
    let mut lines = Lines(document);
    while let Some(line) = lines.next() {
        if line == DOCGEN_OPEN {
            let body = lines
                .0
                .trim_end_matches('\n')
                .strip_suffix(DOCGEN_CLOSE)
                .filter(|body| body.ends_with('\n'))
                .ok_or_else(|| "missing docgen notice page end marker".to_owned())?;
            return Ok(body);
        }
        if line.starts_with("## ") || line.starts_with("<!-- relift:") || line == DOCGEN_CLOSE {
            break;
        }
    }
    Err("missing docgen notice page start marker".into())
}

fn validate_inventory_boundaries(suffix: &str) -> Result<(), String> {
    let mut lines = Lines(suffix);
    let mut last = 0;
    let mut identity_seen = false;
    let mut before_table = false;
    while let Some(line) = lines.next() {
        if let Some((fence, "text")) = fence(line) {
            lines.take_fenced(fence)?;
            continue;
        }
        if line == TABLE {
            before_table = false;
        }
        if let Some(raw) = line.strip_prefix(CARGO_IDENTITIES) {
            let id = match last {
                1 => "cli-cargo-identities",
                2 => "launcher-cargo-identities",
                _ => return Err("misplaced Cargo identity frame".into()),
            };
            if !before_table || identity_seen {
                return Err("misplaced or duplicate Cargo identity frame".into());
            }
            read_cargo_frame(&mut lines, raw, id)?;
            identity_seen = true;
            continue;
        }
        if !before_table
            && last != 0
            && (packaging_annotation(line, ORIGINAL) || packaging_annotation(line, RUST_TEXT))
        {
            continue;
        }
        if line.starts_with("<!-- relift:")
            || line == DOCGEN_OPEN
            || line == DOCGEN_CLOSE
            || fence(line).is_some_and(|(_, rest)| rest.is_empty())
        {
            return Err(format!("unexpected framing in inventory: {line}"));
        }
        let Some(title) = line.strip_prefix("## ") else {
            continue;
        };
        let (order, kind) = match title {
            "Relift CLI Rust dependencies" => (1, "cargo"),
            "Relift launcher Rust dependencies" => (2, "cargo"),
            "Relift launcher npm dependencies" => (3, "npm"),
            "Rust standard library and runtime" => (4, "rust-toolchain"),
            _ => return Err(format!("unknown or unframed notice section: {title}")),
        };
        if order <= last {
            return Err(format!("duplicate or out-of-order notice section: {title}"));
        }
        last = order;
        identity_seen = false;
        before_table = true;
        while let Some(rest) = lines.0.strip_prefix('\n') {
            lines.0 = rest;
        }
        if lines.field(title, "Inventory: ")? != kind {
            return Err(format!("{title}: wrong inventory kind"));
        }
    }
    Ok(())
}

fn read_notice<'a>(lines: &mut Lines<'a>, frame: Frame<'a>) -> Result<Notice<'a>, String> {
    let id = frame.id;
    let heading = format!("## {id}\n");
    lines.0 = lines
        .0
        .strip_prefix(&heading)
        .ok_or_else(|| format!("{id}: mismatched component heading"))?;
    lines.blank(id)?;
    let name = lines.field(id, "Name: ")?;
    let version = lines.field(id, "Version: ")?;
    let spdx = lines.field(id, "SPDX: ")?;
    let source = lines.field(id, "Source: ")?;
    let artifacts = lines.field(id, "Artifacts: ")?;
    lines.blank(id)?;
    let Some((fence, "text")) = lines.next().and_then(fence) else {
        return Err(format!("{id}: expected a fenced notice text"));
    };
    let end = format!("{fence}\n{END}{id} -->\n");
    let text = frame.take_payload(lines, &end)?;
    Ok(Notice {
        id,
        name,
        version,
        spdx,
        source,
        artifacts,
        text,
    })
}

struct Frame<'a> {
    id: &'a str,
    len: usize,
    hash: &'a str,
}

impl<'a> Frame<'a> {
    fn parse(marker: &'a str, kind: &str) -> Result<Self, String> {
        let malformed = || format!("invalid {kind} marker");
        let mut fields = marker
            .strip_suffix(" -->")
            .ok_or_else(malformed)?
            .split(' ');
        let id = fields
            .next()
            .filter(|id| valid_id(id))
            .ok_or_else(malformed)?;
        let len = fields
            .next()
            .filter(|n| !n.starts_with('0') && n.bytes().all(|b| b.is_ascii_digit()))
            .and_then(|n| n.parse::<usize>().ok())
            .filter(|&n| n > 0)
            .ok_or_else(malformed)?;
        let hash = fields
            .next()
            .filter(|hash| sha256_hex(hash))
            .ok_or_else(malformed)?;
        if fields.next().is_some() {
            return Err(malformed());
        }
        Ok(Self { id, len, hash })
    }

    fn take_payload(self, lines: &mut Lines<'a>, end: &str) -> Result<&'a str, String> {
        let Self { id, len, hash } = self;
        // Jump by the declared UTF-8 byte length; markers in the payload are opaque.
        let (payload, rest) = lines
            .0
            .split_at_checked(len)
            .ok_or_else(|| format!("{id}: notice byte length mismatch"))?;
        if !payload.ends_with('\n')
            || payload.trim().is_empty()
            || super::sha256(payload.as_bytes()) != hash
        {
            return Err(format!("{id}: notice hash or byte length mismatch"));
        }
        lines.0 = rest
            .strip_prefix(end)
            .ok_or_else(|| format!("{id}: missing or mismatched end marker or byte length"))?;
        Ok(payload)
    }
}

fn sha256_hex(value: &str) -> bool {
    value.len() == 64
        && value
            .bytes()
            .all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b))
}

fn valid_id(id: &str) -> bool {
    fn alnum(byte: u8) -> bool {
        byte.is_ascii_lowercase() || byte.is_ascii_digit()
    }
    id.as_bytes().first().is_some_and(|&byte| alnum(byte))
        && id
            .bytes()
            .all(|byte| alnum(byte) || matches!(byte, b'.' | b'-'))
}

fn fence(line: &str) -> Option<(&str, &str)> {
    let width = line.bytes().take_while(|&byte| byte == b'`').count();
    (width >= 3).then(|| line.split_at(width))
}

struct Lines<'a>(&'a str);

impl<'a> Lines<'a> {
    fn next(&mut self) -> Option<&'a str> {
        if self.0.is_empty() {
            return None;
        }
        let size = self.0.find('\n').map_or(self.0.len(), |offset| offset + 1);
        let (line, rest) = self.0.split_at(size);
        self.0 = rest;
        Some(line.strip_suffix('\n').unwrap_or(line))
    }

    fn field(&mut self, id: &str, key: &str) -> Result<&'a str, String> {
        self.next()
            .and_then(|line| line.strip_prefix(key))
            .filter(|value| !value.is_empty() && !value.contains('\r'))
            .ok_or_else(|| format!("{id}: expected {key}"))
    }

    fn blank(&mut self, id: &str) -> Result<(), String> {
        if self.next() == Some("") {
            Ok(())
        } else {
            Err(format!("{id}: expected a blank line"))
        }
    }

    fn take_fenced(&mut self, close: &str) -> Result<&'a str, String> {
        let source = self.0;
        loop {
            let before = self.0.len();
            match self.next() {
                Some(line) if line == close => return Ok(&source[..source.len() - before]),
                Some(_) => {}
                None => return Err("unclosed license Markdown fence".into()),
            }
        }
    }
}

#[derive(Debug, PartialEq, Eq)]
pub(crate) struct Inventory<'a> {
    pub lock_sha256: &'a str,
    pub cargo_targets: Option<CargoTargets>,
    pub packages: Vec<Package<'a>>,
}

type CargoTargets = std::collections::BTreeMap<String, Vec<(String, String)>>;

fn read_cargo_frame<'a>(
    lines: &mut Lines<'a>,
    marker: &'a str,
    id: &str,
) -> Result<&'a str, String> {
    let frame = Frame::parse(marker, "Cargo identity frame")?;
    if frame.id != id || lines.next() != Some("<!--") {
        return Err(format!(
            "{id}: mismatched Cargo identity ID or missing payload comment"
        ));
    }
    let end = format!("-->\n<!-- relift:end-cargo-identities-v1 {id} -->\n");
    frame.take_payload(lines, &end)
}

fn read_cargo_targets(raw: &str, lock_sha256: &str) -> Result<CargoTargets, String> {
    let malformed = || "malformed Cargo identity frame; run docgen update".to_owned();
    let mut fields: serde_json::Map<String, serde_json::Value> =
        serde_json::from_str(raw).map_err(|_| malformed())?;
    if fields
        .remove("lock_sha256")
        .as_ref()
        .and_then(serde_json::Value::as_str)
        != Some(lock_sha256)
    {
        return Err("launcher Cargo inventory drift: identity frame lock SHA-256 differs from the table; run docgen update".into());
    }
    let targets: CargoTargets =
        serde_json::from_value(fields.remove("targets").ok_or_else(malformed)?)
            .map_err(|_| malformed())?;
    if !fields.is_empty()
        || targets.is_empty()
        || targets.iter().any(|(target, packages)| {
            target.is_empty()
                || !target
                    .bytes()
                    .all(|b| b.is_ascii_alphanumeric() || b == b'-' || b == b'_')
                || packages.is_empty()
                || packages.windows(2).any(|pair| pair[0] >= pair[1])
        })
    {
        return Err(malformed());
    }
    Ok(targets)
}

#[derive(Debug, PartialEq, Eq)]
pub(crate) struct Package<'a> {
    pub name: &'a str,
    pub version: &'a str,
    pub spdx: String,
    pub targets: &'a str,
    pub files: Vec<(String, &'a str)>,
}

#[derive(Clone, Copy)]
pub(crate) enum Ecosystem {
    Cargo,
    Npm,
}

impl Ecosystem {
    fn framing(self) -> (&'static str, &'static str) {
        match self {
            Self::Cargo => ("Relift launcher Rust dependencies", "cargo"),
            Self::Npm => ("Relift launcher npm dependencies", "npm"),
        }
    }
}

const TABLE: &str = "| Name | Version | License expression | Release targets | Full texts |";
const SEPARATOR: &str = "| --- | --- | --- | --- | --- |";

pub(crate) fn read_launcher_inventory(
    document: &str,
    ecosystem: Ecosystem,
) -> Result<Option<Inventory<'_>>, String> {
    let (title, inventory) = ecosystem.framing();
    let texts = read_texts(document)?;
    let mut lines = Lines(document);
    let mut found = None;
    let mut after_table = false;
    while let Some(line) = lines.next() {
        if let Some(heading) = line.strip_prefix("## ") {
            after_table = false;
            if heading == title {
                if found.is_some() {
                    return Err(format!("duplicate {title} section"));
                }
                found = Some(read_table(&mut lines, title, inventory, &texts)?);
                after_table = true;
            }
        } else if let Some((fence, _)) = fence(line) {
            lines.take_fenced(fence)?;
        } else if after_table && line.trim_start().starts_with('|') {
            return Err(format!("{title}: orphaned row after the inventory table"));
        }
    }
    Ok(found)
}

fn read_table<'a>(
    lines: &mut Lines<'a>,
    title: &str,
    inventory: &str,
    texts: &std::collections::HashMap<String, &'a str>,
) -> Result<Inventory<'a>, String> {
    use std::collections::HashSet;
    let malformed = || format!("malformed {title} section");
    lines.blank(title)?;
    if lines.field(title, "Inventory: ")? != inventory {
        return Err(malformed());
    }
    let lock_sha256 = lines.field(title, "Lockfile SHA-256: ")?;
    if !sha256_hex(lock_sha256) {
        return Err(malformed());
    }
    let mut cargo_targets = None;
    loop {
        match lines.next() {
            Some(TABLE) => break,
            Some(line) if line.starts_with(CARGO_IDENTITIES) => {
                if inventory != "cargo" || cargo_targets.is_some() {
                    return Err(malformed());
                }
                let payload = read_cargo_frame(
                    lines,
                    &line[CARGO_IDENTITIES.len()..],
                    "launcher-cargo-identities",
                )?;
                cargo_targets = Some(read_cargo_targets(payload, lock_sha256)?);
            }
            Some(line) if line.trim_start().starts_with('|') => {
                return Err(format!("{title}: orphaned row before the inventory table"));
            }
            Some(line) if !line.starts_with('#') && fence(line).is_none() => {}
            _ => return Err(malformed()),
        }
    }
    if lines.next() != Some(SEPARATOR) {
        return Err(malformed());
    }
    let mut rows = Vec::new();
    let mut packages_seen = HashSet::new();
    while lines.0.starts_with("| ") {
        let row = lines
            .next()
            .and_then(|r| r.strip_prefix("| ")?.strip_suffix(" |"))
            .ok_or_else(malformed)?;
        let cells: Vec<_> = row.split(" | ").collect();
        let [name, version, spdx, targets, links] = cells.as_slice() else {
            return Err(malformed());
        };
        if name.is_empty() || version.is_empty() || !packages_seen.insert((*name, *version)) {
            return Err(format!(
                "{title}: missing or duplicate package {name} {version}"
            ));
        }
        rows.push((*name, *version, *spdx, *targets, *links));
    }
    let mut packages = Vec::new();
    for (name, version, spdx, targets, mut links) in rows {
        let mut files = Vec::new();
        let mut paths_seen = HashSet::new();
        while !links.is_empty() {
            let (path, link) = links
                .strip_prefix('[')
                .and_then(|s| s.split_once("](#"))
                .ok_or_else(malformed)?;
            let (anchor, tail) = link.split_once(')').ok_or_else(malformed)?;
            let text = texts.get(anchor).ok_or_else(|| {
                format!("{title}: missing notice text for {name} {version}: {anchor}")
            })?;
            let path = decode_cell(path);
            if path.is_empty() || !paths_seen.insert(path.clone()) {
                return Err(format!(
                    "{title}: missing or duplicate notice path for {name} {version}: {path}"
                ));
            }
            files.push((path, *text));
            links = if tail.is_empty() {
                ""
            } else {
                tail.strip_prefix(", ")
                    .filter(|rest| !rest.is_empty())
                    .ok_or_else(malformed)?
            };
        }
        packages.push(Package {
            name,
            version,
            spdx: decode_cell(spdx),
            targets,
            files,
        });
    }
    Ok(Inventory {
        lock_sha256,
        cargo_targets,
        packages,
    })
}

// The shared renderer reuses exact text bytes across artifacts as well as
// across packages. Resolve links against all of its fenced text records.
fn read_texts(document: &str) -> Result<std::collections::HashMap<String, &str>, String> {
    let mut lines = Lines(document);
    let mut texts = std::collections::HashMap::new();
    while let Some(line) = lines.next() {
        if let Some((fence, _)) = fence(line) {
            lines.take_fenced(fence)?;
            continue;
        }
        let Some((label, suffix)) = line
            .strip_prefix("### ")
            .and_then(|s| s.split_once(" text "))
        else {
            continue;
        };
        if !matches!(
            label,
            "launcher" | "cli" | "project" | "toolchain" | "launcher-npm"
        ) || suffix.is_empty()
            || !suffix.bytes().all(|b| b.is_ascii_digit())
        {
            continue;
        }
        let anchor = format!("{label}-text-{suffix}");
        lines.blank(&anchor)?;
        lines.field(&anchor, "Sources: ")?;
        lines.blank(&anchor)?;
        let Some((fence, "text")) = lines.next().and_then(fence) else {
            return Err(format!("{anchor}: expected a fenced notice text"));
        };
        let text = lines.take_fenced(fence)?;
        if text.trim().is_empty() {
            return Err(format!("{anchor}: empty notice text"));
        }
        if texts.insert(anchor.clone(), text).is_some() {
            return Err(format!("duplicate notice text {anchor}"));
        }
    }
    Ok(texts)
}

fn decode_cell(value: &str) -> String {
    value
        .replace("&#124;", "|")
        .replace("&#96;", "`")
        .replace("&#91;", "[")
        .replace("&#93;", "]")
        .replace("&lt;", "<")
        .replace("&gt;", ">")
        .replace("&amp;", "&")
}

#[cfg(test)]
mod tests {
    use super::*;

    fn read_notices(doc: &str) -> Result<Vec<Notice<'_>>, String> {
        split_document(doc).map(|(notices, _)| notices)
    }

    const NOTICE: &str = "## demo-1\n\nName: Example\nVersion: 1.2.3\nSPDX: MIT\nSource: https://example.com/licenses\nArtifacts: launcher, cli\n\n````text\nCopyright 2026\r\n## still-license-text\n```\n\nPermission is hereby granted.\n````\n";

    fn marked(id: &str, block: &str) -> String {
        use sha2::{Digest, Sha256};
        let start = block.find("text\n").unwrap() + "text\n".len();
        let end = block.rfind("\n````\n").unwrap() + 1;
        let body = &block[start..end];
        let hash: String = Sha256::digest(body.as_bytes())
            .iter()
            .map(|b| format!("{b:02x}"))
            .collect();
        format!(
            "<!-- relift:component {id} {} {hash} -->\n{block}<!-- relift:end-component {id} -->\n",
            body.len()
        )
    }

    #[test]
    fn rejects_unframed_mismatched_truncated_and_duplicate_components() {
        let doc = marked("demo-1", NOTICE);
        assert_eq!(read_notices(&doc).unwrap()[0].id, "demo-1");
        for bad in [
            NOTICE.to_owned(),
            doc.replace("Copyright 2026", "Copyright 2027"), // same length, broken hash
            doc.replace("Copyright 2026", "Copyright 2026 ©"), // wrong byte length
            doc.replace("<!-- relift:end-component demo-1 -->\n", ""),
            doc.replace("end-component demo-1", "end-component demo-2"),
            doc.replace("## demo-1", "## demo-2"),
            format!("{doc}\n{doc}"),
        ] {
            assert!(read_notices(&bad).is_err(), "accepted {bad:?}");
        }
    }

    #[test]
    fn matches_the_runtime_markdown_conformance_corpus() {
        let corpus: serde_json::Value = serde_json::from_str(include_str!(
            "../../../runtime/core/tests/fixtures/notice-markdown.corpus.json"
        ))
        .unwrap();
        assert_eq!(
            split_document(corpus["valid"].as_str().unwrap())
                .unwrap()
                .0
                .len(),
            2
        );
        for (name, value) in corpus["invalid"].as_object().unwrap() {
            assert!(
                split_document(value.as_str().unwrap()).is_err(),
                "accepted {name}"
            );
        }
    }

    #[test]
    fn reads_metadata_without_parsing_fenced_license_as_markup() {
        let block = marked("demo-1", NOTICE);
        let doc = format!("{TITLE}\n{DOCGEN_OPEN}\n\n{block}\n{DOCGEN_CLOSE}\n");
        assert_eq!(
            read_notices(&doc).unwrap(),
            [Notice {
                id: "demo-1",
                name: "Example",
                version: "1.2.3",
                spdx: "MIT",
                source: "https://example.com/licenses",
                artifacts: "launcher, cli",
                text: "Copyright 2026\r\n## still-license-text\n```\n\nPermission is hereby granted.\n",
            }]
        );
    }

    #[test]
    fn rejects_duplicate_ids_and_malformed_fences() {
        let block = marked("demo-1", NOTICE);
        assert!(read_notices(&format!("{block}\n{block}")).is_err());
        assert!(read_notices(&block.replace("\n````\n", "\n")).is_err());
    }

    const INVENTORY: &str = "## Relift launcher Rust dependencies\n\nInventory: cargo\nLockfile SHA-256: 0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\n\nExternal normal Cargo dependencies.\n\n| Name | Version | License expression | Release targets | Full texts |\n| --- | --- | --- | --- | --- |\n| demo | 1.2.3 | MIT OR Apache-2.0 | x86_64-unknown-linux-gnu | [fonts/LICENSE&amp;OFL.txt](#launcher-text-001), [APACHE](#launcher-text-002) |\n| other | 1.3.0 | MIT | wasm32-unknown-unknown | [LICENSE](#launcher-text-001) |\n\n### launcher text 001\n\nSources: LICENSE, fonts/LICENSE&amp;OFL.txt\n\n````text\n## pretend section\n```\n\nGrant\n````\n\n### launcher text 002\n\nSources: APACHE\n\n```text\nApache grant\n```\n";

    #[test]
    fn launcher_table_preserves_per_package_paths_to_shared_full_texts() {
        let doc = format!("{NOTICE}\n{INVENTORY}");
        let cargo = read_launcher_inventory(&doc, Ecosystem::Cargo)
            .unwrap()
            .unwrap();
        assert_eq!(
            cargo.lock_sha256,
            "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
        );
        assert_eq!(cargo.packages[0].name, "demo");
        assert_eq!(
            cargo.packages[0].files,
            [
                (
                    "fonts/LICENSE&OFL.txt".into(),
                    "## pretend section\n```\n\nGrant\n"
                ),
                ("APACHE".into(), "Apache grant\n")
            ]
        );
        assert_eq!(
            cargo.packages[1].files,
            [("LICENSE".into(), cargo.packages[0].files[0].1)]
        );
    }

    #[test]
    fn launcher_table_rejects_orphaned_rows_before_its_header() {
        let doc = INVENTORY.replace(
            TABLE,
            &format!("| hidden | 9.0.0 | MIT | All |  |\n{TABLE}"),
        );
        let error = read_launcher_inventory(&doc, Ecosystem::Cargo).unwrap_err();
        assert!(error.contains("orphaned row"), "{error}");
    }

    #[test]
    fn launcher_table_requires_complete_unique_inventory_and_real_texts() {
        assert!(
            read_launcher_inventory(&format!("{INVENTORY}\n{INVENTORY}"), Ecosystem::Cargo)
                .is_err()
        );
        assert!(read_launcher_inventory(
            &INVENTORY.replace("#launcher-text-002", "#unrelated-text-001"),
            Ecosystem::Cargo
        )
        .is_err());
        assert!(read_launcher_inventory(
            &INVENTORY.replace("| other | 1.3.0", "| demo | 1.2.3"),
            Ecosystem::Cargo
        )
        .is_err());
    }

    #[test]
    fn resolves_texts_deduplicated_with_cli_section() {
        let doc = format!("## Relift CLI Rust dependencies\n\n### cli text 001\n\nSources: LICENSE\n\n```text\nShared text\n```\n\n{}", INVENTORY.replace("#launcher-text-001", "#cli-text-001"));
        let cargo = read_launcher_inventory(&doc, Ecosystem::Cargo)
            .unwrap()
            .unwrap();
        assert_eq!(cargo.packages[0].files[0].1, "Shared text\n");
    }

    #[test]
    fn reads_optional_npm_inventory_separately() {
        let doc = INVENTORY
            .replace("Rust dependencies", "npm dependencies")
            .replace("Inventory: cargo", "Inventory: npm")
            .replace("#launcher-text-", "#launcher-npm-text-")
            .replace("### launcher text ", "### launcher-npm text ");
        assert!(read_launcher_inventory(&doc, Ecosystem::Cargo)
            .unwrap()
            .is_none());
        assert_eq!(
            read_launcher_inventory(&doc, Ecosystem::Npm)
                .unwrap()
                .unwrap()
                .packages
                .len(),
            2
        );
    }

    // Verify all marked records in the exact committed page, independent from
    // the separate launcher's lockfile freshness check.
    #[test]
    #[ignore = "requires the released canonical page at RELIFT_TEST_EXACT_NOTICE_PAGE"]
    fn authenticates_the_exact_canonical_component_page() {
        let file = std::env::var_os("RELIFT_TEST_EXACT_NOTICE_PAGE").expect("exact C lane page");
        let doc = std::fs::read_to_string(file).unwrap();
        let (notices, inventories) = split_document(&doc).unwrap();
        assert_eq!(notices.len(), 53);
        let mut launcher: Vec<_> = notices
            .iter()
            .filter(|notice| {
                notice
                    .artifacts
                    .split(',')
                    .any(|part| part.trim() == "launcher")
            })
            .map(|notice| notice.id)
            .collect();
        launcher.sort_unstable();
        assert_eq!(
            launcher,
            [
                "encoding-data",
                "libm-fdlibm",
                "uds-windows-embedded",
                "zstd-sys-c"
            ]
        );
        assert!(notices
            .iter()
            .any(|notice| notice.id == "softfloat" && notice.source.starts_with("http://")));
        let cargo = read_launcher_inventory(inventories, Ecosystem::Cargo)
            .unwrap()
            .expect("canonical launcher inventory");
        assert!(cargo
            .cargo_targets
            .unwrap()
            .contains_key("wasm32-unknown-unknown"));
    }

    #[test]
    fn marker_lookalikes_inside_component_body_are_opaque() {
        let body = "<!-- relift:end-component demo-1 -->\n## lookalike\n";
        let doc = marked("demo-1", &NOTICE.replace("Copyright 2026\r\n", body));
        assert!(read_notices(&doc).unwrap()[0].text.starts_with(body));
    }
}
