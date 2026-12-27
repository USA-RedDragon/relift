//! Forward PS5 control flow, RDNA 2 SOPP and EXP.

use super::Inst;

#[derive(Clone, Copy, Default)]
struct State {
    defined: [u64; 4],
    uniform_scc: bool,
    exported: bool,
}

impl State {
    fn require(self, reg: u32) -> Result<(), String> {
        if self.defined[reg as usize / 64] & (1 << (reg % 64)) == 0 {
            return Err("pixel undefined VGPR on incoming edge".into());
        }
        Ok(())
    }

    fn join(&mut self, other: Self) -> Result<(), String> {
        if self.exported != other.exported {
            return Err("pixel export missing on one path".into());
        }
        self.uniform_scc &= other.uniform_scc;
        for (live, incoming) in self.defined.iter_mut().zip(other.defined) {
            *live &= incoming;
        }
        Ok(())
    }
}

pub(super) fn fallback(
    program: &[Inst],
    users: u32,
    colour: u32,
    inputs: u32,
    mode: u32,
    reason: String,
) -> Result<u32, String> {
    if !program.iter().any(|i| i.name().starts_with("S_CBRANCH_")) {
        return Err(reason);
    }
    if users > 32 || inputs != 2 || colour != 9 || mode != 0xc0000 {
        return Err("pixel branch requires center inputs, MRT0 ABGR32 and mode c0".into());
    }
    let mut offset = 0;
    let starts: Vec<_> = program
        .iter()
        .map(|i| {
            let start = offset;
            offset += i.words();
            start
        })
        .collect();
    let mut incoming = vec![None; program.len()];
    incoming[0] = Some(State::default());
    for (k, i) in program.iter().enumerate() {
        let Some(mut state) = incoming[k] else {
            continue;
        };
        let mut edge = |to: usize, state: State| -> Result<(), String> {
            let slot = incoming.get_mut(to).ok_or("pixel fallthrough past end")?;
            if let Some(old) = slot {
                return old.join(state);
            }
            *slot = Some(state);
            Ok(())
        };
        match i.name() {
            "S_ENDPGM" if state.exported => continue,
            "S_ENDPGM" => return Err("pixel export missing on one path".into()),
            _ if state.exported => return Err("pixel instruction after DONE".into()),
            "S_BRANCH" | "S_CBRANCH_SCC0" | "S_CBRANCH_SCC1" => {
                if i.name() != "S_BRANCH" && !state.uniform_scc {
                    return Err("pixel undefined SCC on incoming edge".into());
                }
                let delta = i.field("SIMM16").ok_or("pixel branch displacement")?;
                if delta & 0x8000 != 0 {
                    return Err("pixel backward branch".into());
                }
                let target = starts[k] + i.words() + delta as usize;
                edge(
                    starts
                        .binary_search(&target)
                        .map_err(|_| "pixel branch target")?,
                    state,
                )?;
                if i.name() == "S_BRANCH" {
                    continue;
                }
            }
            n if n.starts_with("S_CBRANCH_") => {
                return Err("pixel branch observes EXEC or VCC".into());
            }
            "EXP" if i.raw[0] == 0xf800180f => {
                for reg in i.raw[1].to_le_bytes() {
                    state.require(u32::from(reg))?;
                }
                state.exported = true;
            }
            "EXP" => return Err("pixel requires MRT0 ABGR32 DONE VM".into()),
            "S_CMP_LG_U32" | "S_CMP_EQ_U32" => {
                for operand in [i.raw[0] & 255, i.raw[0] >> 8 & 255] {
                    if operand >= users && !matches!(operand, 128..=208 | 255) {
                        return Err("pixel varying SCC condition".into());
                    }
                }
                state.uniform_scc = true;
            }
            "V_MOV_B32" if i.raw[0] & 0xfe01_fe00 == 0x7e00_0200 => {
                let src = i.raw[0] & 511;
                if src >= 256 {
                    state.require(src - 256)?;
                } else if src >= users && !matches!(src, 128..=208 | 240..=248 | 255) {
                    return Err("pixel move reads unknown scalar".into());
                }
                let dst = (i.raw[0] >> 17) & 255;
                state.defined[dst as usize / 64] |= 1 << (dst % 64);
            }
            "V_MBCNT_LO_U32_B32" | "V_MBCNT_HI_U32_B32" => {
                return Err("pixel observes lane numbering".into());
            }
            n if n.starts_with("V_CMP") => return Err("pixel varying SCC condition".into()),
            "S_NOP" | "S_INST_PREFETCH" => {}
            name => return Err(format!("pixel branch unsupported {name}")),
        }
        edge(k + 1, state)?;
    }
    const PROVEN_NO_LIVE_INPUT: u32 = 4;
    Ok(PROVEN_NO_LIVE_INPUT)
}
