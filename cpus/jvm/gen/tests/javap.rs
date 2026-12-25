//! The decode oracle: every instruction of every method of the fixture
//! classes (`tests/fixtures/classes`, both class versions) must decode to
//! the offset, mnemonic and operands `javap -c` prints. Runs when
//! `RELIFT_JAVAP` names javap.

use relift_cpu_jvm::{Operand, decode};

const TYPES: [&str; 8] = [
    "boolean", "char", "float", "double", "byte", "short", "int", "long",
];

/// One instruction as text: offset, mnemonic and operands.
fn ours(code: &[u8], at: usize) -> (String, usize) {
    let i = decode(code, at, None).unwrap_or_else(|e| panic!("at {at}: {e}"));
    let mut ops = Vec::new();
    let mut cases = Vec::new();
    let mut def = None;
    for o in &i.operands {
        match *o {
            Operand::Local(n) => ops.push(n.to_string()),
            Operand::Int(v) => ops.push(v.to_string()),
            Operand::Index(x) => ops.push(format!("#{x}")),
            Operand::Count(c) => ops.push(c.to_string()),
            Operand::Type(t) => ops.push(
                TYPES
                    .get(usize::from(t).wrapping_sub(4))
                    .copied()
                    .unwrap_or("?")
                    .to_string(),
            ),
            Operand::Target(t) if i.name.ends_with("switch") => {
                def = Some(at as i64 + i64::from(t));
            }
            Operand::Target(t) => ops.push((at as i64 + i64::from(t)).to_string()),
            Operand::Case(k, t) => cases.push(format!("{k}: {}", at as i64 + i64::from(t))),
        }
    }
    let mut s = format!("{at}: {}", i.name);
    if !ops.is_empty() {
        s.push(' ');
        s.push_str(&ops.join(", "));
    }
    if let Some(d) = def {
        cases.push(format!("default: {d}"));
        s.push_str(" {");
        s.push_str(&cases.join("; "));
        s.push('}');
    }
    (s, at + i.len as usize)
}

/// The methods of javap's output: descriptor and instructions as text.
fn parse(text: &str) -> Vec<(String, Vec<String>)> {
    let mut out: Vec<(String, Vec<String>)> = Vec::new();
    let mut desc = String::new();
    let mut in_code = false;
    let mut switch: Option<(String, Vec<String>)> = None;
    for raw in text.lines() {
        let line = raw.split(" //").next().unwrap_or("").trim();
        if let Some(d) = line.strip_prefix("descriptor: ") {
            desc = d.to_string();
            in_code = false;
            continue;
        }
        if line == "Code:" {
            out.push((desc.clone(), Vec::new()));
            in_code = true;
            continue;
        }
        if !in_code {
            continue;
        }
        if let Some((head, mut cases)) = switch.take() {
            if line == "}" {
                out.last_mut()
                    .unwrap()
                    .1
                    .push(format!("{head} {{{}}}", cases.join("; ")));
            } else {
                let (k, t) = line.split_once(':').unwrap();
                cases.push(format!("{}: {}", k.trim(), t.trim()));
                switch = Some((head, cases));
            }
            continue;
        }
        let Some((off, rest)) = line.split_once(": ") else {
            if !line.is_empty() && !line.starts_with("stack=") {
                in_code = false;
            }
            continue;
        };
        if off.parse::<u32>().is_err() {
            in_code = false;
            continue;
        }
        let rest = rest.trim_end_matches('{').trim();
        let mut words = rest.splitn(2, ' ');
        let name = words.next().unwrap();
        let args: Vec<&str> = words
            .next()
            .unwrap_or("")
            .split(',')
            .map(str::trim)
            .filter(|s| !s.is_empty())
            .collect();
        let mut s = format!("{off}: {name}");
        if !args.is_empty() {
            s.push(' ');
            s.push_str(&args.join(", "));
        }
        if name.ends_with("switch") {
            switch = Some((s, Vec::new()));
        } else {
            out.last_mut().unwrap().1.push(s);
        }
    }
    out
}

#[test]
fn every_fixture_instruction_agrees_with_javap() {
    let Some(javap) = std::env::var_os("RELIFT_JAVAP") else {
        eprintln!("RELIFT_JAVAP not set; skipping the javap comparison");
        return;
    };
    let classes = relift_cpu_jvm_testkit::classes();
    let mut files: Vec<&str> = classes.methods.iter().map(|m| m.file.as_str()).collect();
    files.dedup();
    let (mut n, mut bad) = (0usize, Vec::new());
    let mut names = std::collections::BTreeSet::new();
    for file in files {
        let path = format!("{}/classes/{file}.class", relift_cpu_jvm_testkit::root());
        let out = relift_proc::command(&javap)
            .args(["-c", "-p", "-s"])
            .arg(&path)
            .output()
            .expect("javap runs");
        assert!(out.status.success(), "javap {path}");
        let theirs = parse(&String::from_utf8_lossy(&out.stdout));
        let mine: Vec<&relift_cpu_jvm_testkit::Method> =
            classes.methods.iter().filter(|m| m.file == file).collect();
        assert_eq!(theirs.len(), mine.len(), "{file}: methods with code");
        for (m, (desc, want)) in mine.iter().zip(&theirs) {
            assert_eq!(&m.desc, desc, "{file}: method order");
            let mut at = 0;
            let mut got = Vec::new();
            while at < m.code.len() {
                let (s, next) = ours(&m.code, at);
                names.insert(s.split(' ').nth(1).unwrap_or("").to_string());
                got.push(s);
                at = next;
            }
            n += got.len();
            if &got != want {
                let k = got
                    .iter()
                    .zip(want)
                    .position(|(a, b)| a != b)
                    .unwrap_or(got.len().min(want.len()));
                bad.push(format!(
                    "{file} {}{}: at line {k}: ours {:?}, javap {:?}",
                    m.name,
                    m.desc,
                    got.get(k),
                    want.get(k)
                ));
            }
        }
    }
    eprintln!(
        "{n} instructions compared, {} mnemonics, {} methods differ",
        names.len(),
        bad.len()
    );
    assert!(
        n > 20000 && names.len() > 200,
        "control: {n} instructions, {} mnemonics",
        names.len()
    );
    assert!(bad.is_empty(), "{}", bad.join("\n"));
}
