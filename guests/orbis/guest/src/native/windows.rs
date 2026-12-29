use crate::Program;
use relift_cpu_x86::{
    lift::{lift_bytes64_jaguar, lift_bytes64_zen2},
    native::{Closed, closed},
};
use relift_orbis_formats::{elf::PT_LOAD, nid};
use std::fmt::Write as _;

pub fn windows_region(p: &Program) -> Result<Closed, String> {
    if p.base & 65535 != 0 || p.image.len() > 256 * 1024 * 1024 {
        return Err("native-x64-address: image alignment or span".into());
    }
    let offset = |a: u64| usize::try_from(a.checked_sub(p.base)?).ok();
    let in_segment = |a: u64, n: usize, flags: u32| {
        p.elf.segments.iter().any(|s| {
            let start = s.vaddr + p.bias;
            s.kind == PT_LOAD
                && s.flags & 5 == flags
                && a >= start
                && a.checked_add(n as u64)
                    .is_some_and(|end| end <= start.saturating_add(s.filesz))
        })
    };
    let decode = |pc| {
        let code = p.image.get(offset(pc)?..)?;
        let lifted = if p.ps5 {
            lift_bytes64_zen2(code, pc)
        } else {
            lift_bytes64_jaguar(code, pc)
        }
        .ok()?;
        in_segment(pc, lifted.len as usize, 5).then_some(lifted.block)
    };
    let read = |a, n| {
        if !in_segment(a, n, 4) {
            return None;
        }
        let mut v = [0u8; 8];
        v.get_mut(..n)?
            .copy_from_slice(p.image.get(offset(a)?..)?.get(..n)?);
        Some(u64::from_le_bytes(v))
    };
    let plan = closed(p.entry(), decode, read, |slot| {
        p.import_at(slot).is_some_and(|i| {
            i.nid.nid == nid("_exit")
                && i.library.as_deref() == Some("libkernel")
                && i.module.as_deref() == Some("libkernel")
        })
    })?;
    if plan.imports.len() != 1 || p.imports.len() != 1 {
        return Err("native-x64-unsupported-import: need one terminating import".into());
    }
    plan.require_baseline(p.base, &p.image)?;
    Ok(plan)
}

pub fn windows_unit(p: &Program, plan: &Closed, id: [u8; 32]) -> String {
    let mut c = String::new();
    let id = id.map(|n| n.to_string()).join(",");
    writeln!(c,"#define NATIVE_BASE UINT64_C({})\n#define NATIVE_ENTRY UINT64_C({})\n#define NATIVE_SLOT UINT64_C({})\n#define NATIVE_SIZE {}\n#define NATIVE_ID {{{id}}}",p.base,p.entry(),plan.imports.first().unwrap(),p.image.len()).unwrap();
    c.push_str("#include \"orbis.h\"\n#include <relift/x64/closed.h>\n");
    c.push_str("static const rl_x64_span spans[] = {\n");
    for s in &p.elf.segments {
        if s.kind == PT_LOAD && s.flags & 1 != 0 {
            writeln!(
                c,
                "    {{UINT64_C({}), UINT64_C({})}},",
                s.vaddr + p.bias,
                s.filesz
            )
            .unwrap();
        }
    }
    c.push_str(r#"};
extern const unsigned char linked_image[];
__asm__(".pushsection .rdata\n.balign 16\nlinked_image:\n.incbin \"c/native.bin\"\n.popsection");
static uint64_t enter(rl_ctx *c,uint8_t *mem)
{
    uint64_t stub=rl_orbis_stub_address(0);
    if(c->pc!=NATIVE_ENTRY || !stub || rl_orbis_ld64(NATIVE_SLOT)!=stub)
        rl_orbis_stop("native-x64-binding", "unexpected entry or terminal import");
    uint32_t status;
    const char *why=rl_x64_closed_run(linked_image,NATIVE_BASE,NATIVE_SIZE,NATIVE_ENTRY,NATIVE_SLOT,spans,sizeof spans/sizeof spans[0],&status);
    if(why)rl_orbis_stop(why,"closed Windows x64 transition");
    c->r[RL_X64_RDI]=status;
    c->pc=stub;
    uint64_t resume=rl_orbis_host_return();
    c->r[RL_X64_RSP]-=8;
    if(!rl_orbis_write(c->r[RL_X64_RSP],&resume,8))rl_orbis_stop("native-x64-stack","terminal import");
    return rl_orbis_miss(c,stub)(c,mem);
}
static const rl_fn_entry entries[]={{NATIVE_ENTRY,1,RL_FN_OVERRIDE | RL_FN_LIFTED,enter}};
const rl_unit rl_unit_native={.abi_version=RL_ABI_VERSION,.ctx_size=sizeof(rl_ctx),.image_id=NATIVE_ID,.fn_count=1,.fns=entries,.name="native"};
"#);
    c
}
