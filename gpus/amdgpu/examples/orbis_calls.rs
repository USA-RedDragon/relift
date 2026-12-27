use relift_gpu_amdgpu::{Decode, Isa};
use sha2::Digest;
use std::collections::{BTreeMap, BTreeSet};

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Stop {
    Missing,
    Unknown,
    Overlap,
    Cycle,
    Return,
    Saved,
    Dependency,
    Caller,
}

fn graph(words: &[u32], saved: u32) -> Result<usize, Stop> {
    let mut work = vec![(0usize, false)];
    let mut active = BTreeSet::new();
    let mut done = BTreeSet::new();
    let mut owner = BTreeMap::new();
    let mut end = 0;
    while let Some((pc, leave)) = work.pop() {
        if leave {
            active.remove(&pc);
            done.insert(pc);
            continue;
        }
        if done.contains(&pc) {
            continue;
        }
        if !active.insert(pc) {
            return Err(Stop::Cycle);
        }
        if owner.contains_key(&pc) {
            return Err(Stop::Overlap);
        }
        let data = words
            .get(pc..)
            .filter(|s| !s.is_empty())
            .ok_or(Stop::Missing)?;
        let i = Isa::Ps5.decode(data).map_err(|_| Stop::Unknown)?;
        let next = pc
            .checked_add(i.words())
            .filter(|&n| n <= words.len())
            .ok_or(Stop::Missing)?;
        end = end.max(next);
        for pos in pc..next {
            if owner.insert(pos, pc).is_some() {
                return Err(Stop::Overlap);
            }
        }
        work.push((pc, true));
        let check = |dst: u32, width: u32| {
            for reg in dst..dst + width {
                if (14..16).contains(&reg) {
                    return Err(Stop::Return);
                }
                if reg >= 106 {
                    return Err(Stop::Dependency);
                }
                if reg < 32 && saved & (1 << (reg / 2)) != 0 {
                    return Err(Stop::Saved);
                }
            }
            Ok(())
        };
        match i.name() {
            "S_SETPC_B64" | "S_SWAPPC_B64" => {
                if i.field("SSRC0") != Some(14) {
                    return Err(Stop::Unknown);
                }
                if i.name() == "S_SWAPPC_B64" {
                    let dst = i.field("SDST").ok_or(Stop::Unknown)?;
                    if dst & 1 != 0 {
                        return Err(Stop::Unknown);
                    }
                    if dst != 14 {
                        check(dst, 2)?;
                    }
                }
                continue;
            }
            "S_BRANCH" | "S_CBRANCH_SCC0" | "S_CBRANCH_SCC1" | "S_CBRANCH_EXECZ"
            | "S_CBRANCH_EXECNZ" | "S_CBRANCH_VCCZ" | "S_CBRANCH_VCCNZ" => {
                let offset = i.field("SIMM16").ok_or(Stop::Unknown)? as i16 as isize;
                let dest = next.checked_add_signed(offset).ok_or(Stop::Missing)?;
                work.push((dest, false));
                if i.name() == "S_BRANCH" {
                    continue;
                }
            }
            "S_NOP" | "S_WAITCNT" | "V_MOV_B32" => {}
            "S_MOV_B32" | "S_MOV_B64" => check(
                i.field("SDST").ok_or(Stop::Unknown)?,
                if i.name() == "S_MOV_B64" { 2 } else { 1 },
            )?,
            "S_GETPC_B64" => return Err(Stop::Dependency),
            _ => return Err(Stop::Unknown),
        }
        work.push((next, false));
    }
    Ok(end)
}

/// Resolve only straight-line MOV/SWAPPC pairs followed by ENDPGM.
/// Callers with intervening work remain unresolved even when present in the manifest.
fn inspect(caller: &[u32], targets: &BTreeMap<u32, Vec<u32>>) -> Result<Vec<(u32, usize)>, Stop> {
    let mut sites = Vec::new();
    let mut code = caller;
    while let [mov, swap, tail @ ..] = code {
        let root = mov & 255;
        if mov & !255 != 0xbe8e0400
            || root >= 32
            || root % 2 != 0
            || root == 14
            || *swap != 0xbe8e210e
        {
            return Err(Stop::Caller);
        }
        sites.push(root / 2);
        code = tail;
    }
    if sites.is_empty() || code != [0xbf810000] {
        return Err(Stop::Caller);
    }
    let mut saved = 0;
    let mut spans = Vec::new();
    for &pair in sites.iter().rev() {
        let body = targets.get(&pair).ok_or(Stop::Missing)?;
        spans.push((pair, graph(body, saved)?));
        saved |= 1 << pair;
    }
    spans.reverse();
    Ok(spans)
}
fn read_record(mut data: &[u8]) -> Result<(usize, Vec<u8>), Stop> {
    fn take<'a>(src: &mut &'a [u8], n: u64) -> Result<&'a [u8], Stop> {
        let bytes = n
            .checked_mul(4)
            .and_then(|v| usize::try_from(v).ok())
            .ok_or(Stop::Missing)?;
        src.split_off(..bytes).ok_or(Stop::Missing)
    }
    fn read<const N: usize>(src: &mut &[u8]) -> Result<[u64; N], Stop> {
        let mut out = [0; N];
        for v in &mut out {
            *v = u64::from_le_bytes(
                *src.split_off(..8)
                    .ok_or(Stop::Missing)?
                    .first_chunk()
                    .ok_or(Stop::Missing)?,
            );
        }
        Ok(out)
    }
    fn words(src: &[u8]) -> Vec<u32> {
        src.as_chunks::<4>()
            .0
            .iter()
            .copied()
            .map(u32::from_le_bytes)
            .collect()
    }
    let h = read::<16>(&mut data)?;
    if h[0] != 0x314c4143
        || h[1] == 0
        || h[1] != h[15]
        || h[2] == 0
        || h[2] > data.len() as u64 / 80
        || h[3] & 255 != 0
        || h[3] >> 48 != 0
    {
        return Err(Stop::Missing);
    }
    let digest = take(&mut data, 8)?;
    let mut rows = Vec::new();
    for j in 0..h[2] {
        let row = read::<10>(&mut data)?;
        let [pc, pair, addr, lo, hi, base, len, tag, perm, n] = row;
        let end = base.checked_add(len).ok_or(Stop::Missing)?;
        if pc != 2 * j + 1
            || pair >= 16
            || 2 * pair + 1 >= (h[11] >> 1) & 31
            || addr & 3 != 0
            || lo == 0
            || hi == 0
            || addr == 0
            || addr >> 48 != 0
            || addr < base
            || addr >= end
            || tag == 0
            || perm & 1 == 0
            || n == 0
            || n > (end - addr) / 4
        {
            return Err(Stop::Missing);
        }
        rows.push(row);
    }
    let code = take(&mut data, h[1])?;
    if sha2::Sha256::digest(code).as_slice() != digest {
        return Err(Stop::Caller);
    }
    let mut targets = BTreeMap::new();
    let mut addresses = BTreeMap::new();
    for row in &rows {
        let pair = row[1] as u32;
        let b = words(take(&mut data, row[9])?);
        if targets.get(&pair).is_some_and(|v| v != &b)
            || addresses
                .insert(pair, row[2])
                .is_some_and(|old| old != row[2])
        {
            return Err(Stop::Caller);
        }
        targets.insert(pair, b);
    }
    if !data.is_empty() {
        return Err(Stop::Caller);
    }
    let spans = inspect(&words(code), &targets)?;
    if spans.len() != rows.len() {
        return Err(Stop::Caller);
    }
    let mut out: Vec<u8> = h.into_iter().flat_map(u64::to_le_bytes).collect();
    out.extend(digest);
    let mut intervals = BTreeMap::new();
    intervals.insert(
        h[3],
        h[3].checked_add(code.len() as u64).ok_or(Stop::Overlap)?,
    );
    for (mut row, &(pair, n)) in rows.into_iter().zip(&spans) {
        if row[1] != u64::from(pair) {
            return Err(Stop::Caller);
        }
        let start = row[2];
        let end = start.checked_add(n as u64 * 4).ok_or(Stop::Overlap)?;
        if intervals
            .insert(start, end)
            .is_some_and(|old| old != end || start == h[3])
        {
            return Err(Stop::Overlap);
        }
        row[9] = n as u64;
        out.extend(row.into_iter().flat_map(u64::to_le_bytes));
    }
    let mut last = 0;
    for (start, end) in intervals {
        if start < last {
            return Err(Stop::Overlap);
        }
        last = end;
    }
    out.extend(code);
    for (pair, n) in spans {
        out.extend(
            targets[&pair][..n]
                .iter()
                .copied()
                .flat_map(u32::to_le_bytes),
        );
    }
    Ok((targets.len(), out))
}

#[cfg(target_os = "linux")]
fn publish(name: &str, data: &[u8]) -> Result<(), Stop> {
    use std::os::unix::fs::{DirBuilderExt, PermissionsExt};
    let io = |_| Stop::Missing;
    let folder = std::path::Path::new(if name == "request" {
        "calls"
    } else {
        "resolved"
    });
    std::fs::DirBuilder::new()
        .mode(0o700)
        .create(folder)
        .map_err(io)?;
    let file = folder.join(name);
    relift_cache::write_if_changed(&file, data).map_err(io)?;
    std::fs::set_permissions(file, std::fs::Permissions::from_mode(0o600)).map_err(io)
}

#[cfg(target_os = "linux")]
fn private(survey: bool) -> Result<(), Stop> {
    use std::fs;
    use std::io::Read;
    use std::os::unix::fs::MetadataExt;
    let io = |_| Stop::Missing;
    let root =
        std::path::PathBuf::from(std::env::var_os("RELIFT_ORBIS_CALLS").ok_or(Stop::Missing)?);
    let uid = fs::metadata("/proc/self").map_err(io)?.uid();
    let dir = fs::symlink_metadata(&root).map_err(io)?;
    if !root.is_absolute() || !dir.is_dir() || dir.uid() != uid || dir.mode() & 0o7777 != 0o700 {
        return Err(Stop::Missing);
    }
    std::env::set_current_dir(root).map_err(io)?;
    let here = fs::metadata(".").map_err(io)?;
    if (here.dev(), here.ino()) != (dir.dev(), dir.ino()) {
        return Err(Stop::Missing);
    }
    if survey {
        let mut bytes = Vec::new();
        std::io::stdin().read_to_end(&mut bytes).map_err(io)?;
        let (out, [n, none, unknown, callers, sites]) = manifest(&bytes)?;
        publish("request", &out)?;
        println!("records {n} no_call {none} unresolved {unknown} callers {callers} sites {sites}");
        return Ok(());
    }
    let meta = fs::symlink_metadata("launch").map_err(io)?;
    if !meta.is_file() || meta.uid() != uid || meta.mode() & 0o077 != 0 || meta.nlink() != 1 {
        return Err(Stop::Missing);
    }
    let mut file = fs::File::open("launch").map_err(io)?;
    let actual = file.metadata().map_err(io)?;
    if (actual.dev(), actual.ino()) != (meta.dev(), meta.ino()) {
        return Err(Stop::Missing);
    }
    let mut data = Vec::new();
    file.read_to_end(&mut data).map_err(io)?;
    let (count, closed) = read_record(&data)?;
    publish("closed", &closed)?;
    println!("closed launch pairs {count}");
    Ok(())
}
fn self_test() -> Result<(), Stop> {
    let record = |code: &[u32]| {
        [code.len() as u32, 1, 1, 1, 0xc0000, 0x88, 0, 0x41]
            .into_iter()
            .chain(code.iter().copied())
            .flat_map(u32::to_le_bytes)
            .collect::<Vec<_>>()
    };
    let good = record(&[0xbe8e0400, 0xbe8e210e, 0xbe8e0402, 0xbe8e210e, 0xbf810000]);
    let none = record(&[0xbf810000]);
    let unproved = record(&[0xbe8e210e, 0xbf810000]);
    let input = [good.clone(), none, unproved, good].concat();
    let (buf, stats) = manifest(&input)?;
    if stats != [4, 1, 1, 1, 2] || buf.len() != 120 || manifest(&input[..input.len() - 1]).is_ok() {
        return Err(Stop::Caller);
    }
    Ok(())
}
#[test]
fn survey_controls() {
    self_test().unwrap();
}
fn sites(words: &[u32], users: u32) -> Result<Vec<(usize, u32)>, Stop> {
    let mut state = BTreeMap::new();
    let mut todo = BTreeSet::from([0usize]);
    let mut owner = BTreeMap::new();
    let initial: [u8; 106] =
        std::array::from_fn(|j| if j < users as usize { j as u8 } else { 255 });
    state.insert(0usize, initial);
    let mut calls = BTreeMap::new();
    while let Some(pc) = todo.pop_first() {
        let i = Isa::Ps5
            .decode(words.get(pc..).ok_or(Stop::Missing)?)
            .map_err(|_| Stop::Unknown)?;
        let next = pc + i.words();
        for j in pc..next {
            if owner.insert(j, pc).is_some_and(|old| old != pc) {
                return Err(Stop::Overlap);
            }
        }
        let mut out = state[&pc];
        let name = i.name();
        let src = i.field("SSRC0").unwrap_or(255) as usize;
        let dst = i.field("SDST").unwrap_or(255) as usize;
        if name == "S_SWAPPC_B64" {
            if src != 14
                || dst != 14
                || out[14] >= 32
                || out[14] % 2 != 0
                || out[14] == 14
                || out[15] != out[14] + 1
            {
                return Err(Stop::Caller);
            }
            calls.insert(pc, u32::from(out[14] / 2));
            out[14..16].fill(255);
        } else if matches!(name, "S_MOV_B32" | "S_MOV_B64") {
            for k in 0..if name == "S_MOV_B32" { 1 } else { 2 } {
                if let Some(x) = out.get_mut(dst + k) {
                    *x = state[&pc].get(src + k).copied().unwrap_or(255);
                }
            }
        } else {
            if name.contains("MOVREL")
                || name.contains("CALL")
                || name.contains("SETPC")
                || name.contains("RFE")
                || name.contains("FORK")
                || name == "S_CODE_END"
            {
                return Err(Stop::Caller);
            }
            if i.encoding().name.contains("SDWA") && name.starts_with("V_CMP") {
                out.fill(255);
            }
            for op in i.op().operands.iter().filter(|op| op.output) {
                let Some(field) = op.field else { continue };
                let scalar = match field {
                    "SDST" | "SDATA" => true,
                    "VDST" => {
                        name.starts_with("V_CMP")
                            || name.contains("READLANE")
                            || name.contains("READFIRSTLANE")
                    }
                    "VDATA" | "DATA" => false,
                    _ => true,
                };
                if scalar {
                    let d = i.field(field).ok_or(Stop::Caller)? as usize;
                    let width = usize::from(op.bits)
                        .div_ceil(32)
                        .max(if name.starts_with("V_CMP") { 2 } else { 1 });
                    for v in out.iter_mut().skip(d).take(width) {
                        *v = 255;
                    }
                }
            }
        }
        let mut send = |to: usize| {
            if let Some(old) = state.get_mut(&to) {
                for (x, y) in old.iter_mut().zip(out) {
                    if *x != y && *x != 255 {
                        *x = 255;
                        todo.insert(to);
                    }
                }
            } else {
                state.insert(to, out);
                todo.insert(to);
            }
        };
        if name == "S_BRANCH" || name.starts_with("S_CBRANCH_") {
            let off = i.field("SIMM16").ok_or(Stop::Unknown)? as i16 as isize;
            send(next.checked_add_signed(off).ok_or(Stop::Missing)?);
        }
        if !matches!(name, "S_ENDPGM" | "S_BRANCH") {
            send(next);
        }
    }
    Ok(calls.into_iter().collect())
}

fn manifest(mut input: &[u8]) -> Result<(Vec<u8>, [usize; 5]), Stop> {
    let mut stats = [0; 5];
    let mut records = BTreeMap::new();
    while !input.is_empty() {
        let hdr = input.split_off(..32).ok_or(Stop::Missing)?;
        let word = |j: usize| u32::from_le_bytes(hdr[4 * j..4 * j + 4].try_into().unwrap());
        let n = word(0) as usize;
        let body = input
            .split_off(..n.checked_mul(4).ok_or(Stop::Missing)?)
            .filter(|b| !b.is_empty())
            .ok_or(Stop::Missing)?;
        stats[0] += 1;
        let code: Vec<_> = body
            .as_chunks::<4>()
            .0
            .iter()
            .copied()
            .map(u32::from_le_bytes)
            .collect();
        let Ok(map) = sites(&code, (word(5) >> 1) & 31) else {
            stats[2] += 1;
            continue;
        };
        if map.is_empty() {
            stats[1] += 1;
            continue;
        }
        let key = (n, sha2::Sha256::digest(body));
        if records.insert(key, map.clone()).is_some_and(|v| v != map) {
            return Err(Stop::Caller);
        }
    }
    if stats[0] == 0 {
        return Err(Stop::Missing);
    }
    stats[3] = records.len();
    let mut buf = Vec::new();
    for ((n, hash), map) in records {
        stats[4] += map.len();
        buf.extend(
            [0x31514552, n as u64, map.len() as u64]
                .into_iter()
                .flat_map(u64::to_le_bytes),
        );
        buf.extend(hash);
        for (pc, pair) in map {
            buf.extend(
                [pc as u64, u64::from(pair), 0, 0]
                    .into_iter()
                    .flat_map(u64::to_le_bytes),
            );
        }
    }
    Ok((buf, stats))
}

fn run() -> Result<(), Stop> {
    let args = std::env::args_os().skip(1).collect::<Vec<_>>();
    if args.len() != 1 {
        return Err(Stop::Missing);
    }
    if args[0] == "--self-test" {
        self_test()?;
        println!("manifest_self_test 1");
        return Ok(());
    }
    #[cfg(target_os = "linux")]
    if args[0] == "--survey" || args[0] == "--read" {
        return private(args[0] == "--survey");
    }
    #[cfg(not(target_os = "linux"))]
    let _ = read_record(&[]);
    Err(Stop::Missing)
}
fn main() {
    std::panic::set_hook(Box::new(|_| eprintln!("call survey refused")));
    if run().is_err() {
        eprintln!("call survey refused");
        std::process::exit(1);
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    const RET: u32 = 0xbe80200e;
    #[test]
    fn private_record_is_trimmed_and_rechecked() {
        let caller = [
            0xbe8e0400u32,
            0xbe8e210e,
            0xbe8e0402,
            0xbe8e210e,
            0xbf810000,
        ];
        let code: Vec<_> = caller.into_iter().flat_map(u32::to_le_bytes).collect();
        let mut record: Vec<_> = [
            0x314c4143u64,
            5,
            2,
            256,
            64,
            1,
            1,
            1,
            1,
            65,
            0,
            8,
            1,
            1,
            1,
            5,
        ]
        .into_iter()
        .flat_map(u64::to_le_bytes)
        .collect();
        record.extend(sha2::Sha256::digest(&code));
        for pair in 0..2u64 {
            record.extend(
                [
                    2 * pair + 1,
                    pair,
                    512 + pair * 256,
                    4,
                    8,
                    256,
                    1024,
                    1,
                    1,
                    2,
                ]
                .into_iter()
                .flat_map(u64::to_le_bytes),
            );
        }
        record.extend(code);
        record.extend(
            [RET, 0xffffffff, RET, 0xffffffff]
                .into_iter()
                .flat_map(u32::to_le_bytes),
        );
        let (count, closed) = read_record(&record).unwrap();
        assert_eq!(count, 2);
        assert_eq!(closed.len() + 8, record.len());
        assert_eq!(read_record(&closed).unwrap().1, closed);
        for n in 0..record.len() {
            assert!(read_record(&record[..n]).is_err());
        }
        record[128] ^= 1;
        assert_eq!(read_record(&record), Err(Stop::Caller));
    }
    #[test]
    fn conditional_pair_must_agree() {
        let mut caller = [0xbe8e0400, 0xbf840001, 0xbe8e0402, 0xbe8e210e, 0xbf810000];
        assert_eq!(sites(&caller, 4), Err(Stop::Caller));
        caller[2] = caller[0];
        assert_eq!(sites(&caller, 4), Ok(vec![(3, 0)]));
    }

    #[test]
    fn reject_clobbered_return() {
        assert_eq!(graph(&[0xbe8e0380, RET], 0), Err(Stop::Return));
    }
    #[test]
    fn reject_nonreturning_path() {
        assert_eq!(graph(&[0xbf840001, RET, 0xbf82ffff], 0), Err(Stop::Cycle));
    }
    #[test]
    fn reject_unknown_transfer() {
        assert_eq!(graph(&[0xbe802000], 0), Err(Stop::Unknown));
    }
    #[test]
    fn accept_swapped_return() {
        assert_eq!(graph(&[0xbe8e210e], 0), Ok(1));
        assert_eq!(graph(&[0xbe80210e], 1), Err(Stop::Saved));
    }
    #[test]
    fn reject_literal_branch() {
        assert_eq!(
            graph(&[0xbf840001, 0xbe8803ff, RET, RET], 0),
            Err(Stop::Overlap)
        );
    }
    #[test]
    fn reject_missing_backing() {
        assert_eq!(graph(&[0xbf840001, RET], 0), Err(Stop::Missing));
        assert_eq!(graph(&[], 0), Err(Stop::Missing));
    }
    #[test]
    fn late_return_and_gap() {
        assert_eq!(
            graph(
                &[0xbf840002, RET, 0xffffffff, 0xbe8803ff, 0x12345678, RET, 0],
                0
            ),
            Ok(6)
        );
    }
    #[test]
    fn two_callees() {
        let caller = [0xbe8e0400, 0xbe8e210e, 0xbe8e0402, 0xbe8e210e, 0xbf810000];
        let mut targets = BTreeMap::from([(0, vec![0xbe820380, RET]), (1, vec![RET])]);
        assert_eq!(inspect(&caller, &targets), Err(Stop::Saved));
        targets.insert(0, vec![0xbe880380, RET]);
        assert_eq!(inspect(&caller, &targets), Ok(vec![(0, 2), (1, 1)]));
    }
}
