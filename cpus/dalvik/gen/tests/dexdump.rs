//! The decoder against `dexdump -d`: for every method of the Android
//! formats fixtures and of `tests/fixtures/ops.dex`, each instruction's
//! code-unit position, length, name, registers, literal, branch offset and
//! constant-pool indices must equal what dexdump prints. Runs when
//! `RELIFT_DEXDUMP` names the dexdump binary (Android build-tools). It sits
//! in the generator crate because only it may start a process
//! (`relift-proc`); it tests `relift-cpu-dalvik`'s generated decode.

use relift_cpu_dalvik::{Operand, decode};

/// One instruction as dexdump prints it.
#[derive(Debug, PartialEq, Eq)]
struct Line {
    pc: usize,
    len: usize,
    name: String,
    regs: Vec<u16>,
    lits: Vec<i64>,
    targets: Vec<i64>,
    indices: Vec<(String, u32)>,
}

/// One method's code: where it starts in the file, its code units and the
/// instructions dexdump printed.
struct Method {
    title: String,
    code: Vec<u16>,
    lines: Vec<Line>,
}

fn kind(dexdump: &str) -> &str {
    match dexdump {
        "call_site" => "site",
        "method_handle" => "handle",
        k => k,
    }
}

fn regs_of(text: &str) -> Vec<u16> {
    let text = match (text.find('{'), text.find('}')) {
        (Some(a), Some(b)) => {
            let inner = &text[a + 1..b];
            if let Some((x, y)) = inner.split_once(" .. ") {
                let x: u16 = x.trim().trim_start_matches('v').parse().unwrap();
                let y: u16 = y.trim().trim_start_matches('v').parse().unwrap();
                return (x..=y).collect();
            }
            inner.to_string()
        }
        _ => text.split(", ").take(3).collect::<Vec<_>>().join(", "),
    };
    text.split(',')
        .map(str::trim)
        .filter_map(|t| t.strip_prefix('v'))
        .filter_map(|t| t.parse().ok())
        .collect()
}

fn parse_line(text: &str, pc: usize) -> Line {
    let (body, comment) = match text.find(" // ") {
        Some(i) => (&text[..i], &text[i + 4..]),
        None => (text, ""),
    };
    let (name, rest) = body.split_once(' ').unwrap_or((body, ""));
    let mut line = Line {
        pc,
        len: 0,
        name: name.to_string(),
        regs: Vec::new(),
        lits: Vec::new(),
        targets: Vec::new(),
        indices: Vec::new(),
    };
    if name.ends_with("-switch-data") || name == "array-data" {
        return line;
    }
    let operands = match rest.find(" \"") {
        Some(i) => &rest[..i],
        None => rest,
    };
    line.regs = regs_of(operands);
    let tail = operands.rsplit(", ").next().unwrap_or("");
    let parts = comment
        .split(", ")
        .chain(tail.contains('@').then_some(tail));
    for part in parts {
        if let Some((k, v)) = part.split_once('@') {
            line.indices
                .push((kind(k).to_string(), u32::from_str_radix(v, 16).unwrap()));
        } else if let Some(h) = part.strip_prefix('+') {
            line.targets.push(i64::from_str_radix(h, 16).unwrap());
        } else if let Some(h) = part.strip_prefix('-') {
            line.targets.push(-i64::from_str_radix(h, 16).unwrap());
        } else if let Some(h) = part.strip_prefix('#') {
            let raw = u64::from_str_radix(h, 16).unwrap();
            let raw = match name {
                "const/high16" => raw << 16,
                "const-wide/high16" => raw << 48,
                _ => raw,
            };
            let lit = if operands.contains("#float") {
                i64::from(raw as u32 as i32)
            } else if operands.contains("#double") {
                raw as i64
            } else {
                let v = operands.rsplit(' ').next().unwrap();
                v.parse().unwrap()
            };
            line.lits.push(lit);
        }
    }
    line
}

fn methods(dex: &[u8], dump: &str) -> Vec<Method> {
    let mut out: Vec<Method> = Vec::new();
    let mut title = String::new();
    let mut size = 0usize;
    for l in dump.lines() {
        if let Some(n) = l.trim_start().strip_prefix("name          : '") {
            title = n.trim_end_matches('\'').to_string();
        }
        if let Some(n) = l.trim_start().strip_prefix("insns size    : ") {
            size = n.split(' ').next().unwrap().parse().unwrap();
        }
        let Some((addr, rest)) = l.split_once(": ") else {
            continue;
        };
        if addr.len() != 6 || !addr.bytes().all(|b| b.is_ascii_hexdigit()) {
            continue;
        }
        let Some((_, insn)) = rest.split_once('|') else {
            continue;
        };
        let Some((pc, text)) = insn.split_once(": ") else {
            continue;
        };
        let pc = usize::from_str_radix(pc, 16).unwrap();
        let file = usize::from_str_radix(addr, 16).unwrap();
        if pc == 0 {
            let code = (0..size)
                .map(|i| u16::from_le_bytes([dex[file + 2 * i], dex[file + 2 * i + 1]]))
                .collect();
            out.push(Method {
                title: title.clone(),
                code,
                lines: Vec::new(),
            });
        }
        let m = out.last_mut().unwrap();
        m.lines.push(parse_line(text, pc));
    }
    for m in &mut out {
        let ends: Vec<usize> = m
            .lines
            .iter()
            .skip(1)
            .map(|l| l.pc)
            .chain([m.code.len()])
            .collect();
        for (l, e) in m.lines.iter_mut().zip(ends) {
            l.len = e - l.pc;
        }
    }
    out
}

fn ours(code: &[u16], pc: usize) -> Line {
    let i = decode(code, pc).unwrap_or_else(|e| panic!("{pc:#06x}: {e}"));
    let mut line = Line {
        pc,
        len: i.len as usize,
        name: i.name.to_string(),
        regs: Vec::new(),
        lits: Vec::new(),
        targets: Vec::new(),
        indices: Vec::new(),
    };
    for o in i.operands {
        match o {
            Operand::Reg(r) => line.regs.push(r),
            Operand::Range(f, n) => line.regs.extend((0..n).map(|k| f + k)),
            Operand::Lit(x) => line.lits.push(x),
            Operand::Target(t) => line.targets.push(i64::from(t)),
            Operand::Index(k, x) => line.indices.push((k.to_string(), x)),
        }
    }
    line
}

#[test]
fn decode_matches_dexdump() {
    let Some(dexdump) = std::env::var_os("RELIFT_DEXDUMP") else {
        eprintln!("RELIFT_DEXDUMP is not set; skipped");
        return;
    };
    let root = concat!(env!("CARGO_MANIFEST_DIR"), "/..");
    let mut files: Vec<std::path::PathBuf> = vec![format!("{root}/tests/fixtures/ops.dex").into()];
    let stage1 = format!("{root}/../../guests/android/formats/tests/fixtures");
    for e in std::fs::read_dir(&stage1).unwrap() {
        let p = e.unwrap().path();
        if p.extension().is_some_and(|x| x == "dex") {
            files.push(p);
        }
    }
    files.sort();
    let (mut insns, mut names, mut bad) = (0usize, std::collections::BTreeSet::new(), Vec::new());
    for f in &files {
        let out = relift_proc::command(&dexdump)
            .arg("-d")
            .arg(f)
            .output()
            .unwrap();
        assert!(out.status.success(), "dexdump {}", f.display());
        let dex = std::fs::read(f).unwrap();
        let dump = String::from_utf8_lossy(&out.stdout);
        let ms = methods(&dex, &dump);
        assert!(!ms.is_empty(), "control: no method in {}", f.display());
        for m in ms {
            for want in &m.lines {
                insns += 1;
                names.insert(want.name.clone());
                let got = ours(&m.code, want.pc);
                if &got != want {
                    bad.push(format!(
                        "{} {}:\n  dexdump {want:?}\n  ours    {got:?}",
                        f.file_name().unwrap().to_string_lossy(),
                        m.title
                    ));
                }
            }
        }
    }
    eprintln!("{insns} instructions, {} distinct names", names.len());
    assert!(insns > 500, "control: only {insns} instructions");
    assert!(
        bad.is_empty(),
        "{} differ:\n{}",
        bad.len(),
        bad[..bad.len().min(20)].join("\n")
    );
}

#[test]
fn undefined_opcodes_do_not_decode() {
    let undefined: Vec<u8> = (0x3e..=0x43)
        .chain([0x73, 0x79, 0x7a])
        .chain(0xe3..=0xf9)
        .collect();
    for op in 0..=255u8 {
        let code = [u16::from(op), 0, 0, 0, 0];
        let r = decode(&code, 0);
        assert_eq!(
            r.is_err(),
            undefined.contains(&op),
            "opcode {op:#04x}: {r:?}"
        );
        assert_eq!(
            relift_cpu_dalvik::lift::has_template(op),
            !undefined.contains(&op)
        );
    }
}
