//! Additional fixed instruction starts, never handler effects. Even with
//! a matched local frame a callee may change memory, banks or the stack.
//! Keep the trampoline unresolved and dispatch with the live machine state.
use super::*;
use relift_ir::Reg;

fn fixed(addr: u16) -> Loc {
    Loc {
        src: FIXED_SOURCE,
        addr,
    }
}

fn installations(report: &Report, slot: u8) -> BTreeSet<u16> {
    let mut targets = BTreeSet::new();
    for (&start, bytes) in &report.code {
        if start.src == RAM_SOURCE || start.addr > u16::MAX - 7 {
            continue;
        }
        let at = |offset| {
            report
                .code
                .get(&Loc {
                    addr: start.addr + offset,
                    ..start
                })
                .map(Vec::as_slice)
        };
        if let [0xa9, lo] = bytes.as_slice()
            && at(2) == Some(&[0x85, slot])
            && let Some([0xa9, hi]) = at(4)
            && at(6) == Some(&[0x85, slot + 1])
        {
            targets.insert(u16::from_le_bytes([*lo, *hi]));
        }
    }
    targets
}

type Code = BTreeMap<Loc, Vec<u8>>;

fn overlaps(code: &Code, pc: u16, len: u16) -> bool {
    code.range(fixed(pc - 2)..=fixed(pc + (len - 1)))
        .any(|(loc, bytes)| {
            loc.addr != pc && u32::from(loc.addr) + bytes.len() as u32 > u32::from(pc)
        })
}

#[derive(Default)]
struct Coverage {
    code: Code,
    saves: BTreeMap<u16, Vec<Reg>>,
    returns: BTreeSet<Loc>,
}

/// Pending exits keep active ancestors separate from finished joins. A
/// backwards branch to a shared epilogue need not be a cycle. The only
/// non-control splits admitted are immediate and zero-page ADC/SBC: both
/// decimal paths fall through, write A and flags, and cannot store.
fn walk(image: &Image, known: &Code, prior: &Coverage, target: u16) -> Option<Coverage> {
    let opts = options();
    let mut found = Coverage::default();
    let mut pending = vec![(target, Some(Vec::new()))];
    let mut active = BTreeSet::new();
    while let Some((pc, entry)) = pending.pop() {
        let Some(mut stack) = entry else {
            active.remove(&pc);
            continue;
        };
        if pc < FIXED
            || active.contains(&pc)
            || prior.saves.get(&pc).is_some_and(|saved| *saved != stack)
        {
            return None;
        }
        if let Some(saved) = found.saves.get(&pc) {
            if *saved != stack {
                return None;
            }
            continue;
        }
        if found.code.len() >= 128 {
            return None;
        }
        let bytes = image.window(pc, None);
        let ins = lift_bytes(&bytes, pc.into(), &opts).ok()?;
        let len = ins.len;
        let next = pc.checked_add(len)?;
        if len == 0
            || [known, &prior.code, &found.code]
                .iter()
                .any(|code| overlaps(code, pc, len))
        {
            return None;
        }
        let bytes = bytes.get(..usize::from(len))?;
        found.code.insert(fixed(pc), bytes.to_vec());
        found.saves.insert(pc, stack.clone());
        active.insert(pc);
        pending.push((pc, None));
        match *bytes {
            [0x40] if stack.is_empty() => continue,
            [0x20, lo, hi] => {
                let callee = u16::from_le_bytes([lo, hi]);
                if stack.len() != 3 || callee < FIXED || !known.contains_key(&fixed(callee)) {
                    return None;
                }
                found.returns.insert(fixed(next));
            }
            [op, offset] if op == 0x80 || op & 0x1f == 0x10 => {
                let to = next.checked_add_signed(i16::from(offset as i8))?;
                pending.push((to, Some(stack.clone())));
                if op == 0x80 {
                    continue;
                }
            }
            [0x69 | 0x65 | 0xe9 | 0xe5, _] if stack.contains(&regs::A) => {}
            _ if ins.transfer || ins.decides => return None,
            _ => local(bytes[0], &ins.block, &mut stack, false)?,
        }
        pending.push((next, Some(stack)));
    }
    (!found.returns.is_empty()).then_some(found)
}

pub(super) fn extend(image: &Image, report: &mut Report, samples: &BTreeSet<(u64, u64)>) {
    let mut added = Coverage::default();
    let mut installs = BTreeMap::new();
    for &(vector, target) in samples {
        if let Some((pc, slot)) = trampoline(image, vector)
            && report
                .unresolved
                .get(&fixed(pc))
                .is_some_and(|m| m.contains(&Miss::Computed))
            && let Ok(target) = u16::try_from(target)
            && installs
                .entry(slot)
                .or_insert_with(|| installations(report, slot))
                .contains(&target)
            && let Some(body) = walk(image, &report.code, &added, target)
        {
            added.code.extend(body.code);
            added.saves.extend(body.saves);
            added.returns.extend(body.returns);
        }
    }
    report.code.extend(added.code);
    report.returns.extend(added.returns);
}
