//! Generate only signatures the manifest actually declares.

use super::{Api, BoxError};
use std::fmt::Write;

pub(super) fn sysv_service(name: &str) -> Option<&'static str> {
    match name {
        "log2@GLIBC_2.2.5" => Some("sysv_log2"),
        "sqrt@GLIBC_2.2.5" => Some("sysv_sqrt"),
        "sqrtf@GLIBC_2.2.5" => Some("sysv_sqrtf"),
        "expf@GLIBC_2.2.5" => Some("sysv_expf"),
        "fminf@GLIBC_2.2.5" => Some("sysv_fminf"),
        "roundf@GLIBC_2.2.5" => Some("sysv_roundf"),
        "vswprintf@GLIBC_2.2.5" => Some("sysv_vswprintf"),
        "__vswprintf_chk@GLIBC_2.4" => Some("sysv_vswprintf_chk"),
        "posix_memalign@GLIBC_2.2.5" => Some("sysv_posix_memalign"),
        "qsort@GLIBC_2.2.5" => Some("sysv_qsort"),
        "wcsnrtombs@GLIBC_2.2.5" => Some("sysv_wcsnrtombs"),
        "mbsnrtowcs@GLIBC_2.2.5" => Some("sysv_mbsnrtowcs"),
        "dl_iterate_phdr@GLIBC_2.2.5" => Some("sysv_dl_iterate_phdr"),
        "strtol@GLIBC_2.2.5" => Some("sysv_strtol"),
        "strtoul@GLIBC_2.2.5" => Some("sysv_strtoul"),
        "strtoull@GLIBC_2.2.5" => Some("sysv_strtoull"),
        "calloc@GLIBC_2.2.5" => Some("sysv_calloc"),
        "wcsrtombs@GLIBC_2.2.5" => Some("sysv_wcsrtombs"),
        "mbsrtowcs@GLIBC_2.2.5" => Some("sysv_mbsrtowcs"),
        "mbstowcs@GLIBC_2.2.5" => Some("sysv_mbstowcs"),
        "wcsncat@GLIBC_2.2.5" => Some("sysv_wcsncat"),
        "wcscmp@GLIBC_2.2.5" => Some("sysv_wcscmp"),
        "wcsdup@GLIBC_2.2.5" => Some("sysv_wcsdup"),
        "wmemcmp@GLIBC_2.2.5" => Some("sysv_wmemcmp"),
        "wmemset@GLIBC_2.2.5" => Some("sysv_wmemset"),
        "strchr@GLIBC_2.2.5" => Some("sysv_strchr"),
        "strrchr@GLIBC_2.2.5" => Some("sysv_strrchr"),
        "strstr@GLIBC_2.2.5" => Some("sysv_strstr"),
        "strcpy@GLIBC_2.2.5" => Some("sysv_strcpy"),
        "strncpy@GLIBC_2.2.5" => Some("sysv_strncpy"),
        "strcat@GLIBC_2.2.5" => Some("sysv_strcat"),
        "strdup@GLIBC_2.2.5" => Some("sysv_strdup"),
        "wcsncpy@GLIBC_2.2.5" => Some("sysv_wcsncpy"),
        "wcslen@GLIBC_2.2.5" => Some("sysv_wcslen"),
        "wmemcpy@GLIBC_2.2.5" | "wmemmove@GLIBC_2.2.5" => Some("sysv_wmemmove"),
        "wmemchr@GLIBC_2.2.5" => Some("sysv_wmemchr"),
        "memcpy@GLIBC_2.14" | "memcpy@GLIBC_2.2.5" | "memmove@GLIBC_2.2.5" => Some("sysv_memmove"),
        "memset@GLIBC_2.2.5" => Some("sysv_memset"),
        "__memcpy_chk@GLIBC_2.3.4" | "__memmove_chk@GLIBC_2.3.4" => Some("sysv_memmove_chk"),
        "__memset_chk@GLIBC_2.3.4" => Some("sysv_memset_chk"),
        "__strcpy_chk@GLIBC_2.3.4" => Some("sysv_strcpy_chk"),
        "__strcat_chk@GLIBC_2.3.4" => Some("sysv_strcat_chk"),
        "__strncpy_chk@GLIBC_2.3.4" => Some("sysv_strncpy_chk"),
        "memcmp@GLIBC_2.2.5" => Some("sysv_memcmp"),
        "memchr@GLIBC_2.2.5" => Some("sysv_memchr"),
        "strlen@GLIBC_2.2.5" => Some("sysv_strlen"),
        "strcmp@GLIBC_2.2.5" => Some("sysv_strcmp"),
        "strncmp@GLIBC_2.2.5" => Some("sysv_strncmp"),
        "newlocale@GLIBC_2.3" | "__newlocale@GLIBC_2.2.5" => Some("sysv_newlocale"),
        "duplocale@GLIBC_2.3" | "__duplocale@GLIBC_2.2.5" => Some("sysv_duplocale"),
        "uselocale@GLIBC_2.3" | "__uselocale@GLIBC_2.3" => Some("sysv_uselocale"),
        "freelocale@GLIBC_2.3" | "__freelocale@GLIBC_2.2.5" => Some("sysv_freelocale"),
        "nl_langinfo_l@GLIBC_2.3" | "__nl_langinfo_l@GLIBC_2.2.5" => Some("sysv_nl_langinfo_l"),
        "wctype_l@GLIBC_2.3" | "__wctype_l@GLIBC_2.2.5" => Some("sysv_wctype_l"),
        "iswctype_l@GLIBC_2.3" | "__iswctype_l@GLIBC_2.2.5" => Some("sysv_iswctype_l"),
        "towlower_l@GLIBC_2.3" | "__towlower_l@GLIBC_2.2.5" => Some("sysv_towlower_l"),
        "towupper_l@GLIBC_2.3" | "__towupper_l@GLIBC_2.2.5" => Some("sysv_towupper_l"),
        "wctob@GLIBC_2.2.5" | "btowc@GLIBC_2.2.5" => Some("sysv_wctob"),
        "__ctype_get_mb_cur_max@GLIBC_2.2.5" => Some("sysv_mb_cur_max"),
        "dladdr@GLIBC_2.2.5" | "dladdr@GLIBC_2.34" => Some("sysv_dladdr"),
        "syscall@GLIBC_2.2.5" => Some("sysv_syscall"),
        "fflush@GLIBC_2.2.5" => Some("sysv_fflush"),
        "getenv@GLIBC_2.2.5" => Some("sysv_getenv"),
        "__errno_location@GLIBC_2.2.5" => Some("sysv_errno"),
        "pthread_self@GLIBC_2.2.5" => Some("sysv_self"),
        "pthread_once@GLIBC_2.2.5" | "pthread_once@GLIBC_2.34" => Some("sysv_once"),
        "pthread_mutex_lock@GLIBC_2.2.5" => Some("sysv_lock"),
        "pthread_mutex_unlock@GLIBC_2.2.5" => Some("sysv_unlock"),
        "malloc@GLIBC_2.2.5" => Some("sysv_malloc"),
        "free@GLIBC_2.2.5" => Some("sysv_free"),
        "realloc@GLIBC_2.2.5" => Some("sysv_realloc"),
        "__cxa_atexit@GLIBC_2.2.5" => Some("sysv_atexit"),
        "__cxa_finalize@GLIBC_2.2.5" => Some("sysv_finalize"),
        _ => None,
    }
}

pub(super) fn arguments(sig: &str, win: bool, limit: usize) -> Result<usize, BoxError> {
    match sig {
        "u64()" => Ok(0),
        "u64(inout_bytes)" => Ok(2),
        _ => {
            let args = sig
                .strip_prefix("u64(")
                .and_then(|s| s.strip_suffix(')'))
                .unwrap_or_default();
            let n = args.split(',').count();
            if n > limit
                || args
                    .split(',')
                    .any(|t| t != "u64" && !(win && matches!(t, "f32" | "f64")))
            {
                return Err(format!("unsupported signature {sig}").into());
            }
            Ok(n)
        }
    }
}

/// Imports from vulkan-1.dll, in gate order.
fn vulkan(plan: &relift_guest::ModulePlan) -> impl Iterator<Item = &String> {
    plan.provided.iter().filter(|k| k.starts_with("vulkan!"))
}

fn elf_names(c: &mut String, elf: &relift_objfile::Object, file: &str) -> std::fmt::Result {
    use relift_objfile::SymbolKind;
    writeln!(c, "#define ELF_BASE {}", elf.bias)?;
    c.push_str("static const struct { uint64_t addr, size, offset; } elf_symbols[] = {\n");
    let mut names = format!("./{file}\0");
    for s in elf.exports().filter(|s| {
        matches!(
            s.kind,
            SymbolKind::Function | SymbolKind::Object | SymbolKind::Other
        ) && !s.name.is_empty()
            && s.value >= elf.bias
    }) {
        writeln!(c, "{{{}ULL, {}ULL, {}}},", s.value, s.size, names.len())?;
        names.push_str(&s.name);
        names.push('\0');
    }
    c.push_str("{0}};\nstatic const uint8_t elf_names[] = {");
    for byte in names.bytes() {
        write!(c, "{byte},")?;
    }
    c.push_str("};\n");
    Ok(())
}

pub(super) fn render(
    api: &Api,
    plan: &relift_guest::ModulePlan,
    hash: &str,
    image: &[u8; 32],
    (win, cpu, input): (bool, &str, &super::Input),
    file: &str,
    redirects: &std::collections::BTreeMap<u64, usize>,
) -> Result<(String, String), BoxError> {
    let x64 = cpu == "x64";
    let version = if x64 && !win { 2 } else { 1 };
    let words = if x64 && !win { 12 } else { 8 };
    let wants_vk = win && (api.vulkan || vulkan(plan).next().is_some());
    let unit = if win {
        relift_windows::lift::unit_symbol(0)
    } else {
        relift_linux::lift::unit_symbol(0)
    };
    let guest = if win { "windows" } else { "linux" };
    let n = &api.namespace;
    let u = n.to_ascii_uppercase();
    let mut h = format!(
        r#"/* ABI SHA256 {hash}. Static clients: lib{n}.a -lm -pthread.
 * Supply valid pointers. The config is copied; user and callbacks live through close.
 * Byte buffers are borrowed in/out (at most 65536); result must not overlap.
 * Each host thread must detach before exit. Close implicitly detaches its caller;
 * BUSY means another thread remains attached or a call is active. Other close
 * results consume a valid handle. Calls may nest synchronously up to 16 deep.
 * A racing caller receives BUSY. Never unload while calls or handles remain. */
#ifndef RELIFT_{u}_H
#define RELIFT_{u}_H
#include <stdint.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {{
#endif
#define {u}_ABI {version}
enum {{ {u}_OK, {u}_ARGUMENT, {u}_IMPORT, {u}_MEMORY, {u}_GUEST, {u}_BUSY, {u}_RESOURCE }};
typedef struct {n}_instance {n}_instance;
"#
    );
    if x64 && !win {
        writeln!(
            h,
            "enum {{{u}_STDIN = {}, {u}_STDOUT, {u}_STDERR}};",
            relift_linux::library::STDIN
        )?;
    }
    if x64 {
        let errno = if win {
            ""
        } else {
            "\n    uint64_t errno_addr; /* Guest TLS address, valid during dispatch. */"
        };
        writeln!(
            h,
            r#"/* A top-level ExitThread detaches the guest thread and writes its DWORD exit code to result. */
enum {{ {u}_THREAD_EXIT = {u}_RESOURCE + 1 }};
typedef struct {n}_frame {n}_frame;
struct {n}_frame {{
    uint64_t args[{words}];
    void *(*map)({n}_frame *, uint64_t, size_t, int);
    uint64_t (*gate)({n}_frame *, const char *);{errno}
}};"#
        )?;
    }
    h.push_str(
        "typedef struct {
    size_t size;
    uint32_t version;
    void *user;
",
    );
    let frame = if x64 && !win {
        format!("#define EMBED_SYSV 1\n#define EMBED_FRAME {n}_frame")
    } else if win {
        format!("#define EMBED_FRAME {n}_frame")
    } else {
        String::new()
    };
    let mut c = format!(
        r#"#include "{n}.h"
{frame}
#include "cpus/{cpu}/embed/call.h"
#define EMBED_HOOKS "guests/{guest}/embed/hooks.h"
#define INSTANCE {n}_instance
#define CONFIG {n}_config
#define OPEN {n}_open
#define CLOSE {n}_close
#define DETACH {n}_thread_detach
static const uint8_t image_id[] = {{"#
    );
    for b in image {
        write!(c, "{b},")?;
    }
    c.push_str("};\n");
    for i in 0..plan.mappings.len() {
        writeln!(c, "extern const uint8_t embed_segment_{i}[];")?;
    }
    c.push_str("static const embed_segment segments[] = {\n");
    for (i, m) in plan.mappings.iter().enumerate() {
        writeln!(
            c,
            "{{{}, {}, {}, {}, {}, embed_segment_{i}}},",
            m.range.start,
            m.range.end,
            u8::from(m.writable),
            u8::from(m.executable),
            m.bytes.len()
        )?;
    }
    c.push_str("};\n");
    c.push_str("static const uint8_t tls_template[] = {");
    for b in &plan.tls {
        write!(c, "{b},")?;
    }
    c.push_str("0};\nstatic const uint32_t tp_relative[] = {");
    for off in &plan.tp_relative {
        write!(c, "{off},")?;
    }
    writeln!(
        c,
        "UINT32_MAX}};\n__attribute__((unused)) static const uint64_t entry = {};",
        plan.entry.unwrap_or(0)
    )?;
    for (label, list) in [("init", &plan.init), ("fini", &plan.fini)] {
        write!(c, "static const uint64_t {label}[] = {{")?;
        for pc in list {
            write!(c, "{pc},")?;
        }
        c.push_str("0};\n");
    }
    if x64 {
        writeln!(
            h,
            "    int (*dispatch)(void *, const char *, {n}_frame *, uint64_t *);"
        )?;
        if !win {
            h.push_str(
                "    void (*fault)(void *, int status, uint64_t pc, const char *import_name);\n    const char *const *environment; /* NULL-terminated KEY=value list, copied at open */\n",
            );
        }
        if win {
            if let super::Input::Pe(images) = input {
                c.push_str("struct pe_module { uint64_t base, size, entry; const char *path; const uint64_t *init; };\nstatic const struct pe_module pe_modules[] = {\n");
                for img in images {
                    let pc = if img.pe.entry == 0 {
                        0
                    } else {
                        img.base() + u64::from(img.pe.entry)
                    };
                    write!(
                        c,
                        "{{{}ull, {}, {pc}ull, {}, (const uint64_t[]){{",
                        img.base(),
                        img.pe.size_of_image,
                        relift_guest::c_string(&format!(r"C:\relift\{}", img.name))
                    )?;
                    if let Some(t) = img.pe.tls() {
                        for cb in t.callbacks {
                            write!(c, "{cb}ull,")?;
                        }
                    }
                    c.push_str("0}},\n");
                }
                c.push_str("};\n");
            }
            c.push_str("static const embed_export pe_exports[] = {\n");
            if let super::Input::Pe(images) = input {
                for img in images.iter().skip(1) {
                    for e in img.pe.exports().1 {
                        let pc = img.base() + u64::from(e.rva);
                        if let Some(name) = e.name
                            && e.forward.is_none()
                            && img.is_code(pc)
                        {
                            writeln!(c, "{{{},{pc}ull}},", relift_guest::c_string(&name))?;
                        }
                    }
                }
            }
            for (name, pc) in &plan.exports {
                writeln!(c, "{{{}, {pc}}},", relift_guest::c_string(name))?;
            }
            if wants_vk {
                c.push_str("{0}};\n#define EMBED_WANT_VULKAN 1\n");
            } else {
                c.push_str("{0}};\n");
            }
            writeln!(
                c,
                "static const char module_file[] = {};",
                relift_guest::c_string(&format!(r"C:\relift\{file}"))
            )?;
            c.push_str("#include \"guests/windows/embed/services.h\"\n");
            if wants_vk {
                writeln!(
                    h,
                    "    void (*vk_get_instance_proc_addr)(void);\n    void (*vk_get_device_proc_addr)(void);"
                )?;
                writeln!(
                    c,
                    "#define VK_BIND {n}_vk_bind\n#define VK_DEVICE_TOKEN {n}_vk_device_token\n#define VK_RETIRE {n}_vk_retire\n#define VK_PROC {n}_vk_proc\n#include \"guests/windows/embed/vk.h\""
                )?;
            }
        }
        writeln!(
            c,
            "#define GUEST_ALLOC {n}_guest_alloc\n#define GUEST_PTR {n}_guest_ptr\n#define GUEST_FREE {n}_guest_free"
        )?;
        if let super::Input::Elf(elf) = input {
            elf_names(&mut c, &elf.object, file)?;
            c.push_str("#include \"guests/linux/embed/services.h\"\n");
        }
        c.push_str("static const embed_import imports[] = {\n");
        for (name, sig) in &api.imports {
            if !win && sig == "runtime" {
                let symbol = sysv_service(name).ok_or("unknown SysV service")?;
                writeln!(
                    c,
                    "{{{}, 0, 0, {symbol}, -1}},",
                    relift_guest::c_string(name)
                )?;
                continue;
            }
            if !win && sig == "reject" {
                writeln!(
                    c,
                    "{{{}, 0, 0, embed_reject, -1}},",
                    relift_guest::c_string(name)
                )?;
                continue;
            }
            let count = arguments(sig, win, words)?;
            let mask = sig[4..sig.len() - 1]
                .split(',')
                .enumerate()
                .fold(0usize, |bits, (i, t)| {
                    bits | (usize::from(t.starts_with('f')) << i)
                });
            writeln!(
                c,
                "{{{}, {count}, {mask}, NULL, -1}},",
                relift_guest::c_string(name)
            )?;
        }
        if win {
            for key in relift_windows::library::SERVICES {
                let symbol = key.replace('!', "_");
                writeln!(c, "{{\"{key}\", 0, 0, svc_{symbol}, -1}},")?;
            }
            for key in vulkan(plan) {
                let symbol = &key["vulkan!".len()..];
                writeln!(c, "{{\"{key}\", 0, 0, NULL, VKG_{symbol}}},")?;
            }
        }
        if !win
            && plan
                .provided
                .iter()
                .any(|s| s == relift_linux::library::TLS_RESOLVER)
        {
            writeln!(
                c,
                "{{\"{}\", 1, 0, embed_tls_addr, -1}},",
                relift_linux::library::TLS_RESOLVER
            )?;
        }
        c.push_str("{0}};\n#include \"cpus/x64/embed/imports.h\"\n");
    }
    if !redirects.is_empty() {
        for (pc, index) in redirects {
            writeln!(
                c,
                "static uint64_t redirect_{pc}(rl_ctx *c, uint8_t *mem) {{ c->pc = GATE_BASE + 4 * {index}; return gate(c, mem); }}"
            )?;
        }
        c.push_str("#define EMBED_REDIRECTS install_redirects\nstatic void install_redirects(embed_image *im) {\n");
        for pc in redirects.keys() {
            if win {
                writeln!(c, "im->table[embed_code_index({pc}ull)] = redirect_{pc};")?;
            } else {
                writeln!(c, "im->table[{pc} >> CODE_SHIFT] = redirect_{pc};")?;
            }
        }
        c.push_str("}\n");
    }
    c.push_str("static int bind(const CONFIG *cfg, embed_callback *gates) {\n");
    for (i, name) in api.imports.keys().enumerate() {
        if !win && matches!(api.imports[name].as_str(), "reject" | "runtime") {
            continue;
        }
        let field = if x64 {
            "dispatch"
        } else {
            writeln!(
                h,
                "    int (*{name})(void *user, uint64_t arg, uint64_t *result);"
            )?;
            name
        };
        writeln!(
            c,
            "    if (!(gates[{i}] = cfg->{field})) return {u}_IMPORT;"
        )?;
    }
    let services = if win {
        relift_windows::library::SERVICES.len() + vulkan(plan).count()
    } else {
        plan.provided.len()
    };
    if wants_vk {
        writeln!(
            c,
            "    if (!cfg->vk_get_instance_proc_addr || !cfg->vk_get_device_proc_addr) return {u}_IMPORT;"
        )?;
    }
    if win {
        h.push_str("    const char *drive_c; /* optional read-only C: root, opened at instance creation */\n    const char *trust_file; /* host-owned verdict, outside guest drives */\n");
    }
    let mut peers = String::new();
    let mut declarations = String::new();
    if let super::Input::Pe(images) = input {
        for i in 1..images.len() {
            let sym = relift_windows::lift::unit_symbol(i);
            writeln!(declarations, "extern const rl_unit {sym};")?;
            write!(peers, ",&{sym}")?;
        }
    }
    writeln!(
        c,
        "    return 0;\n}}\n#define GATES {}\n{declarations}extern const rl_unit {unit};\nstatic const rl_unit *const units[] = {{&{unit}{peers}}};\n#include \"core/embed/module.h\"",
        api.imports.len() + services
    )?;
    writeln!(
        h,
        "}} {n}_config;\nint {n}_open(const {n}_config *, {n}_instance **);\nint {n}_close({n}_instance *);\nint {n}_thread_detach({n}_instance *);"
    )?;
    if x64 {
        writeln!(
            h,
            "/* Guest PC of a declared callback; never a host pointer. */\nuint64_t {n}_guest_gate(const char *name);"
        )?;
        writeln!(
            c,
            "PUBLIC uint64_t {n}_guest_gate(const char *name) {{ return name ? gate_address(NULL, name) : 0; }}"
        )?;
    }
    if x64 && !win {
        writeln!(
            h,
            "/* During dispatch only: resolve args[0] in this image into guest Dl_info at args[1].\n * Unmapped addresses (including synthetic callers) return OK with result 0. */\nint {n}_frame_dladdr({n}_frame *frame, uint64_t *result);\n/* Call a lifted integer callback or method by guest PC. */\nint {n}_guest_call({n}_instance *instance, uint64_t pc, const uint64_t *args, size_t count, uint64_t *out);"
        )?;
        writeln!(
            c,
            r#"PUBLIC int {n}_frame_dladdr({n}_frame *frame, uint64_t *result) {{
    if (!frame || !result) return ARGUMENT;
    rl_ctx *c = ((embed_frame *)frame)->ctx;
    *result = sysv_image_addr(c, c->thread->image->mem, frame->args[0], frame->args[1]);
    return c->pend.kind == RL_PEND_NONE ? SUCCESS : (int)c->pend.code;
}}
PUBLIC int {n}_guest_call({n}_instance *instance, uint64_t pc, const uint64_t *args, size_t count, uint64_t *out) {{
    if (pc < ELF_BASE || count > 12 || (!args && count)) return ARGUMENT;
    uint64_t words[12] = {{0}};
    if (count) memcpy(words, args, count * sizeof *args);
    return invoke(instance, pc, words, NULL, 0, out);
}}"#
        )?;
    }
    if x64 {
        writeln!(
            h,
            "/* Guest memory the host fills for pointer arguments: zeroed, 16-byte aligned,\n * valid through free or close. guest_ptr maps a range of it or of the image\n * (read-only sections stay read-only), NULL elsewhere. */\nint {n}_guest_alloc({n}_instance *, uint64_t size, uint64_t *guest);\nvoid *{n}_guest_ptr({n}_instance *, uint64_t guest, uint64_t size);\nint {n}_guest_free({n}_instance *, uint64_t guest);"
        )?;
    }
    if wants_vk {
        c.push_str("#include \"guests/windows/embed/vk_report.h\"\n");
        writeln!(
            h,
            "/** Guest address with a readable device dispatch key, valid until close.\n * Returns 0 when no device is bound or the token is unavailable. */\nuint64_t {n}_vk_device_token({n}_instance *);"
        )?;
        writeln!(
            h,
            "/* Lend the DLL a host Vulkan handle (VkObjectType: instance 1, physical device 2,\n * device 3, queue 4, command buffer 6). One instance and one device.\n * Binding a host fence (7) blocks close through retirement. Keep it alive\n * and do not reset it until vk_retire succeeds. Up to 64 distinct fences; the host\n * owns submission and must register work before allowing concurrent close.\n * Destroy the DLL's debug report subscription before closing. */\nint {n}_vk_bind({n}_instance *, uint32_t type, uint64_t handle);\n/* BUSY while unsignalled. Device loss releases the pin and returns GUEST. */\nint {n}_vk_retire({n}_instance *, uint64_t fence);\n/* The guest address of a Vulkan command, for SDK structs that carry a\n * vkGetDeviceProcAddr or other function pointer; 0 when unknown. */\nuint64_t {n}_vk_proc({n}_instance *, const char *name);"
        )?;
    }
    for (name, sig) in &api.exports {
        let count = arguments(sig, win, if x64 { 12 } else { 8 })?;
        let mut decl = format!("int {n}_call_{name}({n}_instance *instance, ");
        let mut args = String::new();
        let mut span = "NULL, 0";
        if sig == "u64(inout_bytes)" {
            decl.push_str("uint8_t *data, size_t len, ");
            span = "data, len";
        } else {
            for i in 0..count {
                let kind = sig[4..sig.len() - 1]
                    .split(',')
                    .nth(i)
                    .ok_or("missing argument")?;
                let (ty, conv) = match kind {
                    "f64" => ("double", "bits64"),
                    "f32" => ("float", "bits32"),
                    _ => ("uint64_t", ""),
                };
                write!(decl, "{ty} x{i}, ")?;
                write!(args, "[{i}]={conv}(x{i}),")?;
            }
        }
        decl.push_str("uint64_t *result)");
        writeln!(h, "{decl};")?;
        writeln!(
            c,
            "PUBLIC {decl} {{ return invoke(instance, {}, (uint64_t[12]){{{args}}}, {span}, result); }}",
            plan.exports[name]
        )?;
    }
    h.push_str("#ifdef __cplusplus\n}\n#endif\n#endif\n");
    Ok((h, c))
}

/// Keep the immutable bytes out of runtime recompiles. Quoted byte strings
/// avoid one C expression node per mapped byte on large images.
pub(super) fn data(plan: &relift_guest::ModulePlan) -> Result<String, BoxError> {
    let mut c = String::from("#include <stdint.h>\n");
    let escaped: Vec<_> = (0..=255).map(|b| format!("\\x{b:02x}")).collect();
    for (i, m) in plan.mappings.iter().enumerate() {
        writeln!(c, "const uint8_t embed_segment_{i}[] = \"\"")?;
        for chunk in m.bytes.chunks(512) {
            c.push('"');
            for &b in chunk {
                c.push_str(&escaped[usize::from(b)]);
            }
            c.push_str("\"\n");
        }
        c.push_str(";\n");
    }
    Ok(c)
}
