use std::path::{Path, PathBuf};

use relift_java_formats::class::{ClassFile, Member};
use relift_java_formats::jar::Jar;

const JARS: [&str; 4] = ["ops-v45.jar", "ops-v48.jar", "ops-v49.jar", "midlet.jar"];

fn fixtures() -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/fixtures")
}

#[derive(Debug, Default, PartialEq, Eq)]
struct Method {
    name: String,
    descriptor: String,
    flags: u16,
    stack: Option<(u16, u16)>,
    handlers: Vec<(u16, u16, u16)>,
    frames: Vec<u8>,
    lines: usize,
}

fn parse_javap(text: &str) -> (u16, u16, Vec<Method>) {
    let mut minor = 0;
    let mut major = 0;
    let mut out = Vec::new();
    let mut cur: Option<Method> = None;
    let mut in_handlers = false;
    let mut in_lines = false;
    for raw in text.lines() {
        let line = raw.trim();
        if let Some(v) = line.strip_prefix("minor version: ") {
            minor = v.parse().unwrap();
        } else if let Some(v) = line.strip_prefix("major version: ") {
            major = v.parse().unwrap();
        }
        let indent = raw.len() - raw.trim_start().len();
        if indent == 2 && !line.is_empty() && !line.starts_with('#') {
            in_handlers = false;
            in_lines = false;
            continue;
        }
        if indent == 4 {
            in_handlers = false;
            in_lines = false;
            if let Some(d) = line.strip_prefix("descriptor: ") {
                if let Some(m) = cur.take() {
                    out.push(m);
                }
                cur = Some(Method {
                    descriptor: d.to_owned(),
                    ..Method::default()
                });
                if !d.starts_with('(') {
                    cur = None;
                }
                continue;
            }
            if let (Some(m), Some(f)) = (cur.as_mut(), line.strip_prefix("flags: (0x")) {
                m.flags = u16::from_str_radix(&f[..4], 16).unwrap();
            }
            continue;
        }
        let Some(m) = cur.as_mut() else {
            continue;
        };
        if let Some(rest) = line.strip_prefix("stack=") {
            let mut it = rest.split(", ");
            let stack = it.next().unwrap().parse().unwrap();
            let locals = it
                .next()
                .unwrap()
                .strip_prefix("locals=")
                .unwrap()
                .parse()
                .unwrap();
            m.stack = Some((stack, locals));
        } else if line.starts_with("Exception table:") {
            in_handlers = true;
            in_lines = false;
        } else if line.starts_with("LineNumberTable:") {
            in_lines = true;
            in_handlers = false;
        } else if line.starts_with("StackMapTable:") || line.ends_with(':') {
            in_handlers = false;
            in_lines = false;
        } else if let Some(t) = line.strip_prefix("frame_type = ") {
            m.frames
                .push(t.split_whitespace().next().unwrap().parse().unwrap());
        } else if in_handlers && !line.starts_with("from") {
            let f: Vec<&str> = line.split_whitespace().collect();
            m.handlers.push((
                f[0].parse().unwrap(),
                f[1].parse().unwrap(),
                f[2].parse().unwrap(),
            ));
        } else if in_lines && line.starts_with("line ") {
            m.lines += 1;
        }
    }
    if let Some(m) = cur.take() {
        out.push(m);
    }
    (minor, major, out)
}

fn ours(m: &Member) -> Method {
    Method {
        name: m.name.clone(),
        descriptor: m.descriptor.clone(),
        flags: m.access,
        stack: m.code.as_ref().map(|c| (c.max_stack, c.max_locals)),
        handlers: m
            .code
            .as_ref()
            .map(|c| {
                c.handlers
                    .iter()
                    .map(|h| (h.start, h.end, h.handler))
                    .collect()
            })
            .unwrap_or_default(),
        frames: Vec::new(),
        lines: m.code.as_ref().map_or(0, |c| c.lines.len()),
    }
}

#[test]
fn every_fixture_method_agrees_with_javap() {
    let Some(javap) = std::env::var_os("RELIFT_JAVAP") else {
        eprintln!("RELIFT_JAVAP not set; skipping the javap comparison");
        return;
    };
    let mut compared = 0;
    for jar_name in JARS {
        let mut jar = Jar::open(fixtures().join(jar_name)).unwrap();
        for entry in jar.class_entries().unwrap() {
            let bytes = jar.read(&entry).unwrap();
            let class = ClassFile::parse(&bytes).unwrap();
            if !entry.ends_with(".class") {
                continue;
            }
            let url = format!("jar:file:{}!/{entry}", fixtures().join(jar_name).display());
            let out = relift_proc::command(&javap)
                .args(["-v", "-p", "-c"])
                .arg(&url)
                .output()
                .unwrap();
            assert!(out.status.success(), "javap failed on {jar_name}:{entry}");
            let text = String::from_utf8(out.stdout).unwrap();
            let (minor, major, theirs) = parse_javap(&text);
            assert_eq!((class.minor, class.major), (minor, major), "{entry}");
            let mine: Vec<Method> = class.methods.iter().map(ours).collect();
            assert_eq!(mine.len(), theirs.len(), "{jar_name}:{entry} method count");
            for (a, b) in mine.iter().zip(&theirs) {
                assert_eq!(a.descriptor, b.descriptor, "{jar_name}:{entry}");
                assert_eq!(a.flags, b.flags, "{jar_name}:{entry} {}", a.name);
                assert_eq!(a.stack, b.stack, "{jar_name}:{entry} {}", a.name);
                assert_eq!(a.handlers, b.handlers, "{jar_name}:{entry} {}", a.name);
                assert_eq!(a.frames, b.frames, "{jar_name}:{entry} {}", a.name);
                assert_eq!(a.lines, b.lines, "{jar_name}:{entry} {}", a.name);
                compared += 1;
            }
        }
    }
    assert!(compared > 30, "only {compared} methods compared");
}
