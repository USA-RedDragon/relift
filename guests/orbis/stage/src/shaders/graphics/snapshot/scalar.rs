//! Draw-uniform scalar SSA for guards, indices and marked descriptor words.
//! Pointer roots still require consecutive original words from one load.

use super::{Guard, Inst, Source, State};
use std::collections::BTreeSet;
use std::fmt::{self, Write};

mod alu;
#[cfg(all(test, target_os = "linux"))]
mod math;
#[cfg(all(test, target_os = "linux"))]
mod tests;

pub(super) const BASE: u32 = 1 << 31;

#[derive(Eq, PartialEq)]
struct Expression {
    inputs: Vec<u32>,
    body: String,
}

#[derive(Default, Eq, PartialEq)]
pub(super) struct Graph {
    exprs: Vec<Expression>,
    roots: BTreeSet<u32>,
    exec: [u32; 2],
}

impl Graph {
    fn expr(&mut self, args: &[u32], body: &str) -> u32 {
        if args.contains(&0) {
            return 0;
        }
        let id = BASE + self.exprs.len() as u32;
        let mut body = body.to_owned();
        for (key, input) in ["$a", "$b", "$c"].iter().zip(args) {
            body = body.replace(*key, &format!("v{input}"));
        }
        self.exprs.push(Expression {
            inputs: args.to_vec(),
            body,
        });
        id
    }

    fn literal(&mut self, bits: u64) -> u32 {
        self.expr(&[], &format!("{bits}ULL"))
    }

    pub(super) fn require(&mut self, id: u32) {
        if (BASE..u32::MAX).contains(&id) {
            self.roots.insert(id);
        }
    }

    pub(super) fn emit(&self, c: &mut String, row: usize) -> Result<String, fmt::Error> {
        if self.roots.is_empty() {
            return Ok(String::new());
        }
        self.emit_named(c, &format!("pixel_eval{row}"))?;
        Ok(format!(", .pixel_eval = pixel_eval{row}"))
    }

    pub(super) fn emit_named(&self, c: &mut String, name: &str) -> fmt::Result {
        if self.roots.is_empty() {
            return Ok(());
        }
        writeln!(
            c,
            "static bool {name}(uint32_t id, const void *data, bool (*read_word)(const void *, uint32_t, uint32_t *), uint32_t *out) {{"
        )?;
        writeln!(c, "    (void)data; (void)read_word;\n    switch (id) {{")?;
        for &root in &self.roots {
            let needed = self.needed(root);
            writeln!(c, "    case {root}u: {{")?;
            for id in needed {
                if id < BASE {
                    writeln!(
                        c,
                        "        uint32_t w{id}; if (!read_word(data, {id}u, &w{id})) return false;"
                    )?;
                    writeln!(c, "        uint64_t v{id} = w{id};")?;
                } else {
                    self.emit_step(c, id)?;
                }
            }
            writeln!(c, "        *out = (uint32_t)v{root}; return true;\n    }}")?;
        }
        writeln!(c, "    default: return false;\n    }}\n}}")?;
        Ok(())
    }

    fn needed(&self, root: u32) -> BTreeSet<u32> {
        let mut needed = BTreeSet::new();
        let mut todo = vec![root];
        while let Some(id) = todo.pop() {
            if needed.insert(id) && id >= BASE {
                todo.extend(&self.exprs[(id - BASE) as usize].inputs);
            }
        }
        needed
    }

    fn emit_step(&self, c: &mut String, id: u32) -> fmt::Result {
        let body = &self.exprs[(id - BASE) as usize].body;
        writeln!(c, "        uint64_t v{id} = {body};")?;
        Ok(())
    }

    pub(super) fn forget_exec(&mut self) {
        self.exec = [0; 2];
    }

    fn register(&mut self, state: &State, reg: u32, wide: bool) -> Result<u32, String> {
        let word = |r: u32| match r {
            126 | 127 => Ok(self.exec[(r - 126) as usize]),
            0..=107 => {
                let src = state.0[r as usize];
                if src.pending || src.shift != 0 {
                    Err("pixel snapshot pending or shifted scalar")
                } else {
                    Ok(src.id)
                }
            }
            _ => Ok(0),
        };
        if wide && !reg.is_multiple_of(2) {
            return Err("pixel snapshot unaligned scalar pair".into());
        }
        let lo = word(reg)?;
        Ok(if wide {
            let hi = word(reg + 1)?;
            self.expr(&[lo, hi], "$a | ($b << 32)")
        } else {
            lo
        })
    }

    pub(super) fn branch(
        &mut self,
        name: &str,
        state: &State,
        narrow: bool,
    ) -> Result<Guard, String> {
        let reg = if name.contains("VCC") { 106 } else { 126 };
        let source = self.register(state, reg, !narrow)?;
        if source == 0 {
            return Err(format!("pixel snapshot {name} needs uniform mask"));
        }
        Ok(Guard {
            source: self.expr(&[source], "$a == 0"),
            value: 1,
            equal: name.ends_with("NZ"),
        })
    }

    fn operand(
        &mut self,
        state: &State,
        i: &Inst,
        field: &str,
        scc: u32,
        narrow: bool,
    ) -> Result<u32, String> {
        let Some(code) = i.field(field) else {
            return Ok(0);
        };
        let wide = is_pair(i, field);
        let bits = match code {
            125 => 0,
            0..=127 => {
                if narrow && (matches!(code, 107 | 127) || wide && matches!(code, 106 | 126)) {
                    return Ok(0);
                }
                return self.register(state, code, wide);
            }
            193..=208 if wide => 192u64.wrapping_sub(u64::from(code)),
            240..=248 if wide => [
                0x3fe0_0000_0000_0000,
                0xbfe0_0000_0000_0000,
                0x3ff0_0000_0000_0000,
                0xbff0_0000_0000_0000,
                0x4000_0000_0000_0000,
                0xc000_0000_0000_0000,
                0x4010_0000_0000_0000,
                0xc010_0000_0000_0000,
                0x3fc4_5f30_6dc9_c882,
            ][(code - 240) as usize],
            251 | 252 => {
                let mask = self.register(state, if code == 251 { 106 } else { 126 }, !narrow)?;
                return Ok(self.expr(&[mask], "$a == 0"));
            }
            253 => return Ok(scc),
            255 if wide
                && i.op()
                    .operands
                    .iter()
                    .any(|o| o.field == Some(field) && o.format.starts_with("NUM_I")) =>
            {
                i.field("LITERAL").ok_or("pixel snapshot scalar literal")? as i32 as i64 as u64
            }
            _ => u64::from(
                super::super::indirect::guard_constant(i, code)
                    .ok_or("pixel snapshot scalar source code")?,
            ),
        };
        Ok(self.literal(bits))
    }

    pub(super) fn step(
        &mut self,
        i: &Inst,
        state: &mut State,
        condition: &mut Option<Guard>,
        narrow: bool,
    ) -> Result<bool, String> {
        let name = i.name();
        if name.starts_with("V_CMPX_") || name.contains("SAVEEXEC") || name.starts_with("S_WQM_") {
            self.forget_exec();
        }
        let enc = i.encoding().name;
        if !["SOP1", "SOP2", "SOPC", "SOPK"]
            .iter()
            .any(|&kind| enc.contains(kind))
            || name.contains("SAVEEXEC")
            || name.contains("WREXEC")
            || name.starts_with("S_WQM_")
            || name.starts_with("S_QUADMASK_")
        {
            return Ok(false);
        }
        let dst = i.field("SDST").unwrap_or(0);
        let wide = is_pair(i, "SDST");
        let words = if wide { 2 } else { 1 };
        if dst == 124 && name == "S_MOV_B32" {
            return Ok(false);
        }
        if dst == 126 && (narrow == wide || !matches!(name, "S_MOV_B32" | "S_MOV_B64")) {
            self.forget_exec();
            return Ok(false);
        }
        let cmp = name.starts_with("S_CMP") || name.starts_with("S_BITCMP");
        if !cmp && wide && !dst.is_multiple_of(2) {
            return Err("pixel snapshot scalar destination alignment".into());
        }
        let scc = condition.map_or(0, |g| g.source);
        let mut a = self.operand(state, i, "SSRC0", scc, narrow)?;
        let mut b = self.operand(state, i, "SSRC1", scc, narrow)?;
        if enc.contains("SOPK") {
            let k = i.raw[0] & 65535;
            let imm = if name.ends_with("_U32") {
                k
            } else {
                k as i16 as i32 as u32
            };
            let value = self.literal(u64::from(imm));
            if matches!(name, "S_MOVK_I32" | "S_CMOVK_I32") {
                a = value;
            } else {
                a = self.register(state, dst, false)?;
                b = value;
            }
        }
        if name.starts_with("S_CMOV") || name.starts_with("S_BITSET") {
            b = self.register(state, dst, wide)?;
        }
        let Some((value, flag)) = self.calculate(name, a, b, scc, wide) else {
            return Ok(false);
        };
        if let Some(source) = flag {
            *condition = (source != 0).then_some(Guard {
                source,
                value: 1,
                equal: true,
            });
        }
        if cmp {
            return Ok(true);
        }
        let mut ids = [value, 0];
        if wide {
            ids = [
                self.expr(&[value], "(uint32_t)$a"),
                self.expr(&[value], "$a >> 32"),
            ];
        }
        if dst == 126 {
            self.exec = ids;
        } else if dst != 125 {
            let src = i.raw[0] & 255;
            if matches!(name, "S_MOV_B32" | "S_MOV_B64") && src + words <= 108 && value != 0 {
                let pair = [state.0[src as usize], state.0[(src + words - 1) as usize]];
                state
                    .write(dst, words)?
                    .copy_from_slice(&pair[..words as usize]);
            } else {
                for (slot, id) in state.write(dst, words)?.iter_mut().zip(ids) {
                    *slot = Source {
                        id,
                        ..Source::default()
                    };
                }
            }
        }
        Ok(true)
    }
}

fn is_pair(i: &Inst, field: &str) -> bool {
    i.op()
        .operands
        .iter()
        .any(|o| o.field == Some(field) && o.bits == 64)
}
