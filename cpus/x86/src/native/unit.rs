//! Statically linked entry for a closed region. Host instruction addresses
//! are private; service handlers receive guest addresses only.

use super::Plan;
use std::fmt::Write as _;

impl Plan {
    /// Emit one dispatch unit and link the patched payload directly into RX text.
    /// The adapter defines `native_service` with the signature used here.
    pub fn unit(&self, id: [u8; 32], adapter: &str) -> String {
        self.linked_unit(id, adapter, None)
    }

    /// Emit for a guest whose loader owns both the stack and the exact code reservation.
    pub fn direct_unit(&self, id: [u8; 32], adapter: &str, page: usize) -> String {
        self.linked_unit(id, adapter, Some(page))
    }

    fn linked_unit(&self, id: [u8; 32], adapter: &str, direct: Option<usize>) -> String {
        let page = direct.unwrap_or(4096);
        let prefix = self.entry % page as u64;
        let mut source = format!(
            r#"#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#ifdef RL_NO_NATIVE_EXEC
#error "Native x86-64 execution is not available in player packages; use --emit.exec lifted."
#endif
#include <relift/x64/native.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
extern const unsigned char native_image[];
__asm__(".pushsection .rodata\n.balign {page}\nnative_image:\n.fill {prefix},1,0xcc\n.incbin \"c/native.bin\"\n.balign {page},0xcc\n.popsection");
"#,
        );
        let size = (self.code.len() + prefix as usize).next_multiple_of(page);
        writeln!(source, "#define IMAGE_SIZE {size}").unwrap();
        writeln!(source, "#define IMAGE_PAGE {page}").unwrap();
        writeln!(
            source,
            "#define USE_SLOT {}",
            u8::from(self.stack_slot && direct.is_none())
        )
        .unwrap();
        if direct.is_none() {
            source.push_str(
                "#define native_place rl_x64_native_view\n#define native_release munmap\n",
            );
        }
        source.push_str(adapter);
        writeln!(source, "\n#define GUEST_ENTRY UINT64_C({:#x})", self.entry).unwrap();
        source.push_str(
            r#"static int dispatch(rl_ctx *c, uint8_t *mem, uint64_t arg)
{
    uintptr_t sp = c->r[4];
    if (USE_SLOT) memcpy(mem + (sp - 8), (void *)(sp - 8), 8);
    int result = native_service(c, mem, arg);
    if (result || !USE_SLOT) return result;
    if (c->r[4] != sp) return -1;
    memcpy((void *)(sp - 8), mem + (sp - 8), 8);
    return 0;
}
static uint64_t enter(rl_ctx *c, uint8_t *mem)
{
    uintptr_t page = GUEST_ENTRY - GUEST_ENTRY % IMAGE_PAGE;
    if (native_place(page, native_image, IMAGE_SIZE)) {
        fputs("native-x64-address: cannot place executable at guest address\n", stderr);
        exit(1);
    }
    uintptr_t sp = c->r[4];
    void *stack = (void *)((sp - 8) & ~UINT64_C(4095));
    if (USE_SLOT) {
        if (!mem || sp < 4096 || sp % 8 || mmap(stack, 4096, PROT_READ | PROT_WRITE,
                MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0) != stack) {
            fputs("native-x64-stack: cannot place return slot at guest address\n", stderr);
            exit(1);
        }
        memcpy((void *)(sp - 8), mem + (sp - 8), 8);
    }
    static const rl_x64_native_site sites[] = {
"#,
        );
        for s in &self.sites {
            writeln!(
                source,
                "        {{ GUEST_ENTRY + {}, GUEST_ENTRY + {}, UINT64_C({:#x}) }},",
                s.pc, s.next, s.arg
            )
            .unwrap();
        }
        source.push_str(r#"    };
    c->pc = GUEST_ENTRY;
    int result = rl_x64_native_run(c, mem, sites, sizeof sites / sizeof sites[0], dispatch);
    if (USE_SLOT && munmap(stack, 4096)) result = -1;
    if (native_release((void *)page, IMAGE_SIZE)) result = -1;
    if (result != RL_PENDING || c->pend.kind == RL_PEND_NONE) {
        fputs("native-x64-unavailable: need Linux x86-64, XSAVE, OSXSAVE, SSE2, enabled x87/SSE, Syscall User Dispatch, SIGSYS and SIGILL delivery; check the guest boundary\n", stderr);
        exit(1);
    }
    return RL_PENDING;
}
"#);
        writeln!(
            source,
            "static const rl_fn_entry functions[] = {{{{ GUEST_ENTRY, {}, RL_FN_OVERRIDE | RL_FN_LIFTED, enter }}}};",
            self.code.len()
        )
        .unwrap();
        let id = id.map(|n| n.to_string()).join(",");
        writeln!(source,r#"const rl_unit rl_unit_native = {{ .abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .image_id = {{ {id} }}, .fn_count = 1, .fns = functions, .name = "native" }};"#).unwrap();
        source
    }
}
