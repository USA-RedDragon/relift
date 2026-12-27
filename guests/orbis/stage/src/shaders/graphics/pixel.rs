//! Forward PS5 control flow, RDNA 2 SOPP and EXP.

use super::Inst;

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
    incoming[0] = Some(false);
    for (k, i) in program.iter().enumerate() {
        let Some(mut exported) = incoming[k] else {
            continue;
        };
        let mut edge = |to: usize, exported: bool| -> Result<(), String> {
            let slot = incoming.get_mut(to).ok_or("pixel fallthrough past end")?;
            if slot.is_some_and(|old| old != exported) {
                return Err("pixel export missing on one path".into());
            }
            *slot = Some(exported);
            Ok(())
        };
        match i.name() {
            "S_ENDPGM" if exported => continue,
            "S_ENDPGM" => return Err("pixel export missing on one path".into()),
            _ if exported => return Err("pixel instruction after DONE".into()),
            "S_BRANCH" | "S_CBRANCH_SCC0" | "S_CBRANCH_SCC1" => {
                let delta = i.field("SIMM16").ok_or("pixel branch displacement")?;
                if delta & 0x8000 != 0 {
                    return Err("pixel backward branch".into());
                }
                let target = starts[k] + i.words() + delta as usize;
                edge(
                    starts
                        .binary_search(&target)
                        .map_err(|_| "pixel branch target")?,
                    exported,
                )?;
                if i.name() == "S_BRANCH" {
                    continue;
                }
            }
            n if n.starts_with("S_CBRANCH_") => {
                return Err("pixel branch observes EXEC or VCC".into());
            }
            "EXP" if i.raw[0] == 0xf800180f => exported = true,
            "EXP" => return Err("pixel requires MRT0 ABGR32 DONE VM".into()),
            _ => {}
        }
        edge(k + 1, exported)?;
    }
    Err(reason)
}
