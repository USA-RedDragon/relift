use std::fmt::Write as _;

use relift_orbis::Program;
use relift_orbis_formats::elf::{PT_LOAD, PT_SCE_RELRO, PT_TLS, r};
use relift_stage::BoxError;

#[derive(Clone, Copy, Default)]
struct Template {
    addr: u64,
    init: u64,
    size: u64,
    offset: u64,
}

#[derive(Default)]
pub(super) struct Tls {
    templates: Vec<Template>,
    align: u64,
    size: u64,
}

impl Tls {
    pub(super) fn layout(main: &mut Program, companions: &mut [Program]) -> Result<Self, BoxError> {
        let mut tls = Self::default();
        for p in std::iter::once(&*main).chain(companions.iter()) {
            let template = if let Some(s) = p.elf.segment(PT_TLS) {
                if s.filesz > s.memsz || (s.align > 1 && !s.align.is_power_of_two()) {
                    return Err("invalid Orbis TLS segment".into());
                }
                if s.memsz == 0 {
                    tls.templates.push(Template::default());
                    continue;
                }
                let align = s.align.max(8);
                tls.align = tls.align.max(align);
                tls.size = round(
                    tls.size
                        .checked_add(s.memsz)
                        .ok_or("Orbis TLS size overflow")?,
                    align,
                )?;
                let first = s.offset & (s.align.max(1) - 1);
                if first != 0 {
                    tls.size = tls
                        .size
                        .checked_add(align - first)
                        .ok_or("Orbis TLS size overflow")?;
                }
                let addr = s
                    .vaddr
                    .checked_add(p.bias)
                    .ok_or("invalid Orbis TLS template address")?;
                if s.filesz != 0 && !mapped(p, addr, s.filesz) {
                    return Err("Orbis TLS template outside its image".into());
                }
                Template {
                    addr,
                    init: s.filesz,
                    size: s.memsz,
                    offset: tls.size,
                }
            } else {
                Template::default()
            };
            tls.templates.push(template);
        }
        for (i, p) in std::iter::once(main).chain(companions).enumerate() {
            let Some(d) = &p.elf.dynamic else { continue };
            let t = tls.templates[i];
            for x in d.rela.iter().chain(&d.jmprel) {
                if !matches!(x.kind, r::DTPMOD64 | r::DTPOFF64 | r::TPOFF64) {
                    continue;
                }
                if t.size == 0 {
                    return Err("Orbis TLS relocation without a TLS segment".into());
                }
                if x.kind != r::DTPMOD64 || x.sym != 0 || x.addend != 0 {
                    return Err("unsupported Orbis TLS relocation".into());
                }
                let value = u64::try_from(i)?
                    .checked_add(1)
                    .ok_or("Orbis TLS module ID overflow")?;
                let addr = x
                    .offset
                    .checked_add(p.bias)
                    .ok_or("invalid Orbis TLS relocation slot")?;
                if !mapped(p, addr, 8) {
                    return Err("Orbis TLS relocation slot outside its image".into());
                }
                let off = usize::try_from(addr - p.base)?;
                p.image
                    .get_mut(off..)
                    .and_then(|s| s.get_mut(..8))
                    .ok_or("invalid Orbis TLS relocation slot")?
                    .copy_from_slice(&value.to_le_bytes());
            }
        }
        Ok(tls)
    }

    pub(super) fn module_id(&self, image_index: usize) -> usize {
        self.templates
            .get(image_index)
            .filter(|t| t.size != 0)
            .map_or(0, |_| image_index + 1)
    }

    pub(super) fn declarations(&self, out: &mut String) -> std::fmt::Result {
        if self.size == 0 {
            return Ok(());
        }
        out.push_str("static const rl_orbis_tls_template tls_templates[] = {\n");
        for t in &self.templates {
            writeln!(
                out,
                "    {{ {:#x}ull, {}ull, {}ull, {}ull }},",
                t.addr, t.init, t.size, t.offset
            )?;
        }
        out.push_str("};\n");
        Ok(())
    }

    pub(super) fn initializer(&self, out: &mut String) -> std::fmt::Result {
        if self.size == 0 {
            return Ok(());
        }
        writeln!(
            out,
            "        .tls_templates = tls_templates, .tls_count = {}, .tls_extent = {}ull, .tls_max_align = {}ull,",
            self.templates.len(),
            self.size,
            self.align
        )
    }
}

fn round(n: u64, align: u64) -> Result<u64, BoxError> {
    Ok(n.checked_add(align - 1)
        .ok_or("Orbis TLS alignment overflow")?
        & !(align - 1))
}

fn mapped(p: &Program, addr: u64, size: u64) -> bool {
    let Some(end) = addr.checked_add(size) else {
        return false;
    };
    p.elf.segments.iter().any(|s| {
        matches!(s.kind, PT_LOAD | PT_SCE_RELRO)
            && s.vaddr
                .checked_add(p.bias)
                .is_some_and(|lo| addr >= lo && lo.checked_add(s.memsz).is_some_and(|hi| end <= hi))
    })
}
