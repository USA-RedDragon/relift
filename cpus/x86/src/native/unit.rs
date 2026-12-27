//! Statically linked entry for a closed region. Host instruction addresses
//! are private; service handlers receive guest addresses only.

use super::Plan;
use std::fmt::Write as _;

impl Plan {
    /// Emit one dispatch unit and link the patched payload directly into RX text.
    /// The adapter defines `native_service` with the signature used here.
    pub fn unit(&self, id: [u8; 32], adapter: &str) -> String {
        let mut source = String::from(
            r#"#include <relift/x64/native.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
extern const unsigned char native_text[];
__asm__(".pushsection .text\n.balign 16\nnative_text:\n.incbin \"c/native.bin\"\n.popsection");
"#,
        );
        source.push_str(adapter);
        writeln!(source, "\n#define GUEST_ENTRY UINT64_C({:#x})", self.entry).unwrap();
        source.push_str(
            r#"static int dispatch(rl_ctx *c, uint8_t *mem, uint64_t arg)
{
    uint64_t resume = c->pc;
    uint64_t guest = GUEST_ENTRY + (resume - (uintptr_t)native_text);
    c->pc = guest;
    if (!arg) c->r[1] = guest;
    int result = native_service(c, mem, arg);
    if (result) return result;
    if (c->pc != guest) return -1;
    c->pc = resume;
    return 0;
}
static uint64_t enter(rl_ctx *c, uint8_t *mem)
{
    static const rl_x64_native_site sites[] = {
"#,
        );
        for s in &self.sites {
            writeln!(source,"        {{ (uintptr_t)(native_text + {}), (uintptr_t)(native_text + {}), UINT64_C({:#x}) }},",s.pc,s.next,s.arg).unwrap();
        }
        source.push_str(r#"    };
    c->pc = (uintptr_t)native_text;
    int result = rl_x64_native_run(c, mem, sites, sizeof sites / sizeof sites[0], dispatch);
    if (result != RL_PENDING || c->pend.kind == RL_PEND_NONE) {
        fputs("native-x64-unavailable: need Linux x86-64, XSAVE, OSXSAVE, SSE2, enabled x87/SSE, Syscall User Dispatch, SIGSYS and SIGILL delivery; check the guest boundary\n", stderr);
        exit(1);
    }
    return RL_PENDING;
}
"#);
        writeln!(
            source,
            "static const rl_fn_entry functions[] = {{{{ GUEST_ENTRY, {}, 0, enter }}}};",
            self.code.len()
        )
        .unwrap();
        let id = id.map(|n| n.to_string()).join(",");
        writeln!(source,r#"const rl_unit rl_unit_native = {{ .abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .image_id = {{ {id} }}, .fn_count = 1, .fns = functions, .name = "native" }};"#).unwrap();
        source
    }
}
