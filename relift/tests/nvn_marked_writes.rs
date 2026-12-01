//! Every write the Switch NVN layer makes into guest memory sets its write
//! marks (`nvn_wrote`, `nvn_st8` to `nvn_st64` in
//! `runtime/guests/switch/nvn/nvn_priv.h`): pages a capture tracks are found
//! written from the marks alone, so an unmarked write leaves stale bytes in
//! the capture the GPU reads. This scan holds the layer's sources to that:
//!
//! - no `rl_st8` to `rl_st64` call, but into the host buffers listed in
//!   [`HOST_STORES`];
//! - every `memcpy`, `memmove` or `memset` whose destination is guest memory
//!   (`mem + ...` and the other names in [`GUEST`]), and every store through
//!   `mem[...]` or a cast of `mem + ...`, is followed by an `nvn_wrote`
//!   before its function ends (a loop of stores is marked once after it),
//!   but the copies listed in [`UNMARKED_COPIES`].
//!
//! A writer through a pointer of another name is beyond a scan; the marks
//! check (`debug.check_marks`) finds those at run time. Every exception must
//! still match a line, so the lists cannot go stale.

use std::path::{Path, PathBuf};

/// Names a guest memory base goes by in the layer's sources.
const GUEST: [&str; 5] = ["mem", "r->mem", "rq.mem", "g_set.mem", "hos.vm.base"];

/// `rl_stNN` stores allowed: (file, first argument, why).
const HOST_STORES: [(&str, &str, &str); 4] = [
    (
        "nvn_counters.c",
        "b",
        "a host buffer of a report's bytes, written into guest memory through the marking path",
    ),
    (
        "nvn_draw.c",
        "c0",
        "a host copy of a CUDA kernel's constant bank, given to the GPU",
    ),
    (
        "nvn_xfb.c",
        "b",
        "a host buffer of a control word, written into guest memory through the marking path",
    ),
    (
        "nvn_xfb.c",
        "st->xfb.counters.map",
        "the transform feedback counters' host-mapped GPU buffer",
    ),
];

/// Copies into guest memory allowed with no `nvn_wrote`: (file, line text, why).
const UNMARKED_COPIES: [(&str, &str, &str); 1] = [(
    "nvn_watch.c",
    "memmove(mem + a, segs[k].src + (a - segs[k].addr), b - a);",
    "nvn_track_write: a replay write puts its bytes into the captures itself and must not dirty the page",
)];

fn nvn_dir() -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR")).join("../runtime/guests/switch/nvn")
}

fn sources() -> Vec<(String, String)> {
    let mut out: Vec<(String, String)> = std::fs::read_dir(nvn_dir())
        .expect("nvn sources")
        .filter_map(|e| {
            let p = e.ok()?.path();
            (p.extension()? == "c").then(|| {
                let name = p.file_name().unwrap().to_string_lossy().into_owned();
                (name, std::fs::read_to_string(&p).expect("read"))
            })
        })
        .collect();
    out.sort();
    out
}

/// Whether line l holds code (not a comment line).
fn code(l: &str) -> bool {
    let t = l.trim_start();
    !(t.starts_with("//") || t.starts_with("/*") || t.starts_with('*'))
}

/// The first argument of the call to `f(` at byte i of l.
fn first_arg(l: &str, i: usize, f: &str) -> String {
    let rest = &l[i + f.len()..];
    let mut depth = 0;
    let mut end = rest.len();
    for (k, c) in rest.char_indices() {
        match c {
            '(' => depth += 1,
            ')' if depth == 0 => {
                end = k;
                break;
            }
            ')' => depth -= 1,
            ',' if depth == 0 => {
                end = k;
                break;
            }
            _ => {}
        }
    }
    rest[..end].trim().to_string()
}

/// Whether expression e starts with a guest memory base plus an offset.
fn guest_dest(e: &str) -> bool {
    let e = e.trim_start_matches('(').trim_start();
    GUEST.iter().any(|g| {
        e.strip_prefix(g)
            .is_some_and(|r| r.trim_start().starts_with('+'))
    })
}

/// Calls of name `f(` in l (not as part of a longer name), by byte offset.
fn calls<'a>(l: &'a str, f: &'a str) -> impl Iterator<Item = usize> + 'a {
    l.match_indices(f).filter_map(move |(i, _)| {
        let before = l[..i].chars().next_back();
        (!before.is_some_and(|c| c.is_alphanumeric() || c == '_')).then_some(i)
    })
}

/// Whether the write on line i of lines is marked by an `nvn_wrote` before its function ends (its closing brace in
/// the first column).
fn marked_after(lines: &[&str], i: usize) -> bool {
    for l in &lines[i..] {
        if l.contains("nvn_wrote(") {
            return true;
        }
        if l.starts_with('}') {
            return false;
        }
    }
    false
}

#[test]
fn the_nvn_layers_guest_memory_writes_set_write_marks() {
    let mut bad = Vec::new();
    let mut used_host = [false; HOST_STORES.len()];
    let mut used_copy = [false; UNMARKED_COPIES.len()];
    let srcs = sources();
    assert!(
        srcs.len() > 20,
        "nvn sources not found at {}",
        nvn_dir().display()
    );
    for (name, text) in &srcs {
        let lines: Vec<&str> = text.lines().collect();
        for (i, l) in lines.iter().enumerate() {
            if !code(l) {
                continue;
            }
            for w in ["rl_st8(", "rl_st16(", "rl_st32(", "rl_st64("] {
                for at in calls(l, w) {
                    let arg = first_arg(l, at, w);
                    match HOST_STORES.iter().position(|(f, a, _)| f == name && *a == arg) {
                        Some(k) => used_host[k] = true,
                        None => bad.push(format!(
                            "{name}:{}: {} into {arg}: use nvn_st{} (guest memory) or list it in HOST_STORES",
                            i + 1,
                            l.trim(),
                            &w[5..w.len() - 1]
                        )),
                    }
                }
            }
            for w in ["memcpy(", "memmove(", "memset("] {
                for at in calls(l, w) {
                    if !guest_dest(&first_arg(l, at, w)) || marked_after(&lines, i) {
                        continue;
                    }
                    match UNMARKED_COPIES
                        .iter()
                        .position(|(f, t, _)| f == name && *t == l.trim())
                    {
                        Some(k) => used_copy[k] = true,
                        None => bad.push(format!(
                            "{name}:{}: {}: a copy into guest memory with no nvn_wrote after it",
                            i + 1,
                            l.trim()
                        )),
                    }
                }
            }
            let t = l.trim();
            for g in GUEST {
                let indexed = t.starts_with(&format!("{g}[")) && store_op(t);
                let cast = t.starts_with("*(") && t.contains(&format!("({g} +")) && store_op(t);
                if (indexed || cast) && !marked_after(&lines, i) {
                    bad.push(format!(
                        "{name}:{}: {t}: a raw store into guest memory; use nvn_st*",
                        i + 1
                    ));
                }
            }
        }
    }
    for (k, (f, a, why)) in HOST_STORES.iter().enumerate() {
        if !used_host[k] {
            bad.push(format!(
                "HOST_STORES lists {f} {a} ({why}), which no line matches any more"
            ));
        }
    }
    for (k, (f, t, why)) in UNMARKED_COPIES.iter().enumerate() {
        if !used_copy[k] {
            bad.push(format!(
                "UNMARKED_COPIES lists {f} `{t}` ({why}), which no line matches any more"
            ));
        }
    }
    assert!(
        bad.is_empty(),
        "unmarked guest memory writes in the NVN layer:\n{}",
        bad.join("\n")
    );
}

/// Whether statement t assigns (`=`, `+=` and the like, not `==`) at its top level after its target.
fn store_op(t: &str) -> bool {
    let b = t.as_bytes();
    let mut depth = 0i32;
    for k in 0..b.len() {
        match b[k] {
            b'(' | b'[' => depth += 1,
            b')' | b']' => depth -= 1,
            b'=' if depth == 0 => {
                let prev = if k > 0 { b[k - 1] } else { b' ' };
                let next = b.get(k + 1).copied().unwrap_or(b' ');
                return next != b'=' && !matches!(prev, b'=' | b'!' | b'<' | b'>');
            }
            _ => {}
        }
    }
    false
}

#[test]
fn the_scan_finds_unmarked_writes() {
    let lines = [
        "    memcpy(mem + a, src, n);",
        "    x = 1;",
        "}",
        "    for (i = 0; i < n; i++)",
        "        mem[a + i] = 0;",
        "    nvn_wrote(mem, a, n);",
    ];
    assert!(!marked_after(&lines, 0));
    assert!(marked_after(&lines, 4));
    assert!(guest_dest(&first_arg(
        "memset(r->mem + at, 0, 4);",
        0,
        "memset("
    )));
    assert!(!guest_dest(&first_arg(
        "memset(local, 0, 4);",
        0,
        "memset("
    )));
    assert!(store_op("mem[a + 1] = 3;"));
    assert!(store_op("*(uint32_t *)(mem + a) |= 3;"));
    assert!(!store_op("mem[a] == 3;"));
    assert_eq!(
        calls("x = nvn_rl_st64(a); rl_st64(b, 0, v);", "rl_st64(").count(),
        1
    );
}
