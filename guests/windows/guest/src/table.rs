//! The C and assembly that describe a program to the runtime
//! (`runtime/guests/windows/win.h`): the units, the modules, the reverse
//! stubs of every guest function the system may call, the import slots and
//! the system functions whose callback positions and roles the runtime
//! knows (from the callback table, `callbacks.txt`).

use std::collections::BTreeMap;
use std::fmt::Write as _;

use relift_objfile::pe::ImportName;

use crate::program::Image;

/// The bytes of one reverse stub in the stub section.
pub const STUB_BYTES: u64 = 32;

/// The name of the stub section in the host part.
pub const STUB_SECTION: &str = ".rlstub";

/// The C symbol of an image's description (`rl_win_desc` in `win.h`).
pub const DESC_SYMBOL: &str = "rl_win_image";

/// One callback position of a system function.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Callback {
    /// The argument is a guest function.
    Arg(u8),
    /// The argument points at a structure with a guest function at the offset.
    Field(u8, u32),
    /// The two arguments bound an array of guest functions.
    Array(u8, u8),
    /// The argument is a guest function when the second argument equals the value.
    ArgIf(u8, u8, i64),
}

/// What the runtime does around a call besides it.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Role {
    /// Nothing.
    None,
    /// An unwind whose target lands in the runtime.
    Unwind,
    /// A capture of the caller's registers.
    Capture,
    /// GetProcAddress.
    GetProc,
    /// AddVectoredExceptionHandler: the runtime's own handler stays first.
    Veh,
    /// VirtualAlloc: a committed executable range is run-time code.
    Valloc,
    /// VirtualProtect: a range becomes run-time code or stops being it.
    Vprotect,
    /// VirtualFree: a range stops being run-time code.
    Vfree,
}

impl Role {
    fn code(self) -> u16 {
        match self {
            Role::None => 0,
            Role::Unwind => 1,
            Role::Capture => 2,
            Role::GetProc => 3,
            Role::Veh => 4,
            Role::Valloc => 5,
            Role::Vprotect => 6,
            Role::Vfree => 7,
        }
    }
}

/// A system function the callback table names.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Func {
    /// Its name.
    pub name: String,
    /// Its callback positions.
    pub callbacks: Vec<Callback>,
    /// Its role.
    pub role: Role,
}

/// Reads the callback table: one function per line, `name item...`, with
/// items `arg:N`, `field:N:OFFSET`, `array:N:M`, `argif:N:M:VALUE` and
/// `role:unwind|capture|getproc|veh|valloc|vprotect|vfree`; `#` starts a
/// comment.
///
/// # Errors
///
/// A line that does not read.
pub fn parse_callbacks(text: &str) -> Result<Vec<Func>, String> {
    let mut out: BTreeMap<String, Func> = BTreeMap::new();
    for (n, line) in text.lines().enumerate() {
        let line = line.split('#').next().unwrap_or("").trim();
        if line.is_empty() {
            continue;
        }
        let bad = || format!("callbacks line {}: {line}", n + 1);
        let mut words = line.split_whitespace();
        let name = words.next().ok_or_else(bad)?.to_string();
        let f = out.entry(name.clone()).or_insert(Func {
            name,
            callbacks: Vec::new(),
            role: Role::None,
        });
        for w in words {
            let parts: Vec<&str> = w.split(':').collect();
            let num = |i: usize| {
                parts
                    .get(i)
                    .and_then(|s| s.parse::<i64>().ok())
                    .ok_or_else(bad)
            };
            let small = |i: usize| num(i).and_then(|v| u8::try_from(v).map_err(|_| bad()));
            let cb = match parts[0] {
                "arg" => Some(Callback::Arg(small(1)?)),
                "field" => Some(Callback::Field(
                    small(1)?,
                    u32::try_from(num(2)?).map_err(|_| bad())?,
                )),
                "array" => Some(Callback::Array(small(1)?, small(2)?)),
                "argif" => Some(Callback::ArgIf(small(1)?, small(2)?, num(3)?)),
                "role" => {
                    f.role = match parts.get(1).copied() {
                        Some("unwind") => Role::Unwind,
                        Some("capture") => Role::Capture,
                        Some("getproc") => Role::GetProc,
                        Some("veh") => Role::Veh,
                        Some("valloc") => Role::Valloc,
                        Some("vprotect") => Role::Vprotect,
                        Some("vfree") => Role::Vfree,
                        _ => return Err(bad()),
                    };
                    None
                }
                _ => return Err(bad()),
            };
            if let Some(cb) = cb
                && !f.callbacks.contains(&cb)
            {
                f.callbacks.push(cb);
            }
        }
    }
    Ok(out.into_values().collect())
}

/// The name an import is matched by: its name, or nothing for an ordinal.
fn import_name(n: &ImportName) -> Option<&str> {
    match n {
        ImportName::Name(_, s) => Some(s),
        ImportName::Ordinal(_) => None,
    }
}

/// The stub section's assembly for one image: a 32-byte stub per guest
/// function of `stubs` (sorted), each entering the runtime's `rl_win_rev`
/// with the function in rax and the image's description in r11. Then a
/// 32-byte landing stub per guest address of `lands` (sorted): the system's
/// unwind jumps there with the target frame's registers, and the stub
/// enters the runtime's `rl_win_land_to` with the address in r10.
pub fn stubs_asm(stubs: &[u64], lands: &[u64]) -> String {
    let mut s = String::new();
    s.push_str(
        "    .section .rlstub,\"xr\"\n    .p2align 5\n    .globl rl_win_stubs\nrl_win_stubs:\n",
    );
    for g in stubs {
        let _ = writeln!(
            s,
            "    movabsq ${g:#x}, %rax\n    leaq {DESC_SYMBOL}(%rip), %r11\n    jmpq *__imp_rl_win_rev(%rip)\n    .balign 32, 0xcc"
        );
    }
    for g in lands {
        let _ = writeln!(
            s,
            "    movabsq ${g:#x}, %r10\n    jmpq *__imp_rl_win_land_to(%rip)\n    .balign 32, 0xcc"
        );
    }
    s
}

fn c_string(s: &str) -> String {
    let mut o = String::from("\"");
    for ch in s.chars() {
        match ch {
            '"' | '\\' => {
                o.push('\\');
                o.push(ch);
            }
            c if c.is_ascii_graphic() || c == ' ' => o.push(c),
            c => {
                let _ = write!(o, "\\x{:02x}", u32::from(c) & 0xFF);
            }
        }
    }
    o.push('"');
    o
}

/// The description of one image (`module.c`): its units (C symbols), its
/// stubs in order, its import slots, and the program's address range.
pub fn module_c(
    img: &Image,
    units: &[String],
    stubs: &[u64],
    program: (u64, u64),
    image_id: [u8; 32],
) -> String {
    let mut s = String::new();
    s.push_str("#include \"win.h\"\n\nRL_TEXT_BOUNDS_DEFINE()\n\n");
    for u in units {
        let _ = writeln!(s, "extern const rl_unit {u};");
    }
    s.push_str("extern const char rl_win_stubs[];\n\nstatic const rl_unit *const units[] = {");
    for u in units {
        let _ = write!(s, " &{u},");
    }
    s.push_str(" 0 };\n\nstatic const uint8_t image_id[32] = {");
    for b in image_id {
        let _ = write!(s, " {b},");
    }
    s.push_str(" };\n\nstatic const rl_win_stub stubs[] = {\n");
    for (i, g) in stubs.iter().enumerate() {
        let _ = writeln!(
            s,
            "    {{ {g:#x}ull, rl_win_stubs + {} }},",
            i as u64 * STUB_BYTES
        );
    }
    s.push_str("    { 0, 0 }\n};\n\nstatic const rl_win_import imports[] = {\n");
    let mut count = 0usize;
    for imp in img.pe.imports() {
        for e in &imp.entries {
            let name = import_name(&e.name).map_or("0".to_string(), c_string);
            let _ = writeln!(
                s,
                "    {{ {:#x}ull, {name} }},",
                img.base() + u64::from(e.iat)
            );
            count += 1;
        }
    }
    s.push_str("    { 0, 0 }\n};\n\n");
    let _ = writeln!(
        s,
        "__declspec(dllexport) rl_win_desc {DESC_SYMBOL} = {{\n    RL_WIN_DESC_MAGIC, 0, {}, {:#x}ull, {:#x}ull, {:#x}ull, {:#x}ull, image_id,\n    units, {}, stubs, {}, imports, {count},\n}};",
        c_string(&img.name),
        img.base(),
        img.pe.size_of_image,
        program.0,
        program.1,
        units.len(),
        stubs.len(),
    );
    s
}

/// The runtime's table of the system functions it knows (`callbacks.c`):
/// `funcs` sorted by name, with their callback positions and roles.
pub fn callbacks_c(funcs: &[Func]) -> String {
    let mut funcs: Vec<&Func> = funcs.iter().collect();
    funcs.sort_by(|a, b| a.name.as_bytes().cmp(b.name.as_bytes()));
    let mut s = String::from("#include \"win.h\"\n\nconst rl_win_cb rl_win_cbs[] = {\n");
    let mut firsts = Vec::new();
    let mut n = 0usize;
    for f in &funcs {
        firsts.push(n);
        for cb in &f.callbacks {
            let (kind, a, b, off, v) = match *cb {
                Callback::Arg(a) => (1, a, 0, 0, 0),
                Callback::Field(a, o) => (2, a, 0, o, 0),
                Callback::Array(a, b) => (3, a, b, 0, 0),
                Callback::ArgIf(a, b, v) => (4, a, b, 0, v),
            };
            let _ = writeln!(s, "    {{ {kind}, {a}, {b}, 0, {off}u, {v}ll }},");
            n += 1;
        }
    }
    s.push_str("    { 0, 0, 0, 0, 0, 0 }\n};\n\nconst rl_win_func rl_win_funcs[] = {\n");
    for (i, f) in funcs.iter().enumerate() {
        let _ = writeln!(
            s,
            "    {{ {}, {}, {}, {}, 0 }},",
            c_string(&f.name),
            firsts[i],
            f.callbacks.len(),
            f.role.code()
        );
    }
    let _ = writeln!(
        s,
        "    {{ 0, 0, 0, 0, 0 }}\n}};\n\nconst uint32_t rl_win_func_count = {};",
        funcs.len()
    );
    s
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_callback_table_reads_every_item_kind() {
        let f = parse_callbacks(
            "# c\nqsort arg:3\nRegisterClassExW field:0:8\n_initterm array:0:1\nSetWindowLongPtrW argif:2:1:-4\nRtlUnwindEx role:unwind\nAddVectoredExceptionHandler arg:1\nAddVectoredExceptionHandler role:veh\nVirtualAlloc role:valloc\nVirtualProtect role:vprotect\nVirtualFree role:vfree\n",
        )
        .expect("reads");
        let by: BTreeMap<_, _> = f.iter().map(|f| (f.name.as_str(), f)).collect();
        assert_eq!(by["qsort"].callbacks, vec![Callback::Arg(3)]);
        assert_eq!(
            by["RegisterClassExW"].callbacks,
            vec![Callback::Field(0, 8)]
        );
        assert_eq!(by["_initterm"].callbacks, vec![Callback::Array(0, 1)]);
        assert_eq!(
            by["SetWindowLongPtrW"].callbacks,
            vec![Callback::ArgIf(2, 1, -4)]
        );
        assert_eq!(by["RtlUnwindEx"].role, Role::Unwind);
        assert_eq!(by["AddVectoredExceptionHandler"].role, Role::Veh);
        assert_eq!(by["VirtualAlloc"].role, Role::Valloc);
        assert_eq!(by["VirtualProtect"].role, Role::Vprotect);
        assert_eq!(by["VirtualFree"].role, Role::Vfree);
        assert_eq!(
            by["AddVectoredExceptionHandler"].callbacks,
            [Callback::Arg(1)]
        );
        assert!(parse_callbacks("x what:1").is_err());
    }

    #[test]
    fn stubs_are_thirty_two_bytes_apart_and_name_the_description() {
        let a = stubs_asm(&[0x1400_0100, 0x1400_0200], &[0x1400_0300]);
        assert_eq!(a.matches(".balign 32").count(), 3);
        assert!(a.contains("movabsq $0x14000300, %r10"));
        assert!(a.contains("movabsq $0x14000100, %rax"));
        assert!(a.contains("leaq rl_win_image(%rip), %r11"));
    }

    #[test]
    fn the_runtime_table_is_sorted_by_name() {
        let f = parse_callbacks("b arg:1\na arg:0 arg:2\n").expect("reads");
        let c = callbacks_c(&f);
        let (ia, ib) = (c.find("\"a\"").expect("a"), c.find("\"b\"").expect("b"));
        assert!(ia < ib);
        assert!(c.contains("{ \"a\", 0, 2, 0, 0 }"));
        assert!(c.contains("{ \"b\", 2, 1, 0, 0 }"));
        assert!(c.contains("rl_win_func_count = 2;"));
    }
}
