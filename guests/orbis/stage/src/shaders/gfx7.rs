//! Sea Islands PGM_LO addresses are in units of 256 bytes. Only immutable
//! byte matches at those addresses can select a module at submit time.
use super::{BoxError, Program, elf};
use std::fmt::Write;

struct Shader {
    pc: u64,
    pixel: bool,
    code: Vec<u32>,
    spv: Vec<u32>,
}

#[derive(Default)]
pub(super) struct Catalog(Vec<Shader>);

impl Catalog {
    pub(super) fn is_empty(&self) -> bool {
        self.0.is_empty()
    }

    pub(super) fn discover(&mut self, p: &Program) -> Result<(), BoxError> {
        for s in &p.elf.segments {
            if !matches!(s.kind, elf::PT_LOAD | elf::PT_SCE_RELRO) || s.filesz == 0 {
                continue;
            }
            let addr = s.vaddr.checked_add(p.bias).ok_or("invalid load")?;
            let off = usize::try_from(addr.checked_sub(p.base).ok_or("invalid base")?)?;
            let data = p
                .image
                .get(off..)
                .and_then(|x| x.get(..usize::try_from(s.filesz).ok()?))
                .ok_or("invalid file-backed load")?;
            for start in ((addr.wrapping_neg() as usize & 255)..data.len()).step_by(256) {
                let mut words = data[start..]
                    .as_chunks::<4>()
                    .0
                    .iter()
                    .copied()
                    .take(64)
                    .map(u32::from_le_bytes);
                let Some(first) = words.next() else { continue };
                if !matches!(
                    first >> 25,
                    0 | 0x11..=0x1e | 0x22 | 0x3e | 0x3f | 0x40..=0x4b | 0x58..=0x5b | 0x5f | 0x68 | 0x69 | 0x6c
                ) {
                    continue;
                }
                let mut code: Vec<_> = std::iter::once(first).chain(words).collect();
                let Some(len) = relift_gpu_amdgpu::gfx7::program_words(&code) else {
                    continue;
                };
                code.truncate(len);
                let [.., export, _, _] = code[..] else {
                    continue;
                };
                let pixel = !relift_gpu_amdgpu::gfx7::has_fetch(&code) && export == 0xf800180f;
                if let Ok(spv) = relift_gpu_amdgpu::gfx7::lower(&code, pixel) {
                    self.0.push(Shader {
                        pc: addr + start as u64,
                        pixel,
                        code,
                        spv,
                    });
                }
            }
        }
        Ok(())
    }

    pub(super) fn emit(&self, c: &mut String) -> Result<(&'static str, usize), BoxError> {
        for (i, s) in self.0.iter().enumerate() {
            for (name, words) in [("code", &s.code), ("spv", &s.spv)] {
                writeln!(c, "static const uint32_t ci_{name}{i}[] = {{")?;
                for row in words.chunks(8) {
                    for v in row {
                        write!(c, " {v:#x},")?;
                    }
                    c.push('\n');
                }
                writeln!(c, "}};")?;
            }
        }
        writeln!(c, "static const rl_orbis_graphics graphics[] = {{")?;
        for (i, s) in self.0.iter().enumerate() {
            writeln!(
                c,
                "    {{ .source = {:#x}ull, .stage = {}, .wave_size = 64, .user_sgprs = {}, .code = ci_code{i}, .code_bytes = sizeof ci_code{i}, .spv = ci_spv{i}, .spv_bytes = sizeof ci_spv{i} }},",
                s.pc,
                if s.pixel { 1 } else { 3 },
                if relift_gpu_amdgpu::gfx7::has_fetch(&s.code) {
                    6
                } else if relift_gpu_amdgpu::gfx7::has_sample(&s.code) {
                    12
                } else {
                    0
                }
            )?;
        }
        writeln!(c, "}};")?;
        Ok(("graphics", self.0.len()))
    }
}
