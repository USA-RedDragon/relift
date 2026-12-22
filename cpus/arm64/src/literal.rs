const WORDS: usize = 5;

pub fn address_offset(bytes: &[u8]) -> Option<i32> {
    let ([bl, literal, ldr, sxtw, add], _) = bytes.get(..WORDS * 4)?.as_chunks::<4>() else {
        return None;
    };
    let ldr = u32::from_le_bytes(*ldr);
    let n = ldr & 31;
    (u32::from_le_bytes(*bl) == 0x9400_0002
        && n < 30
        && ldr == 0xb940_03c0 | n
        && u32::from_le_bytes(*sxtw) == 0x9340_7c00 | (n << 5) | n
        && u32::from_le_bytes(*add) == 0x8b1e_0000 | (n << 5) | n)
        .then(|| i32::from_le_bytes(*literal))
}

fn branch_offset(word: u32) -> i64 {
    i64::from((word << 6) as i32 >> 6) * 4
}

pub fn captures_pc(bytes: &[u8]) -> bool {
    let Some(offset) = address_offset(bytes) else {
        return false;
    };
    let mut at = WORDS * 4;
    let mut seen = [usize::MAX; 16];
    for i in 0..seen.len() {
        if at < WORDS * 4 {
            return false;
        }
        if seen[..i].contains(&at) {
            return true;
        }
        seen[i] = at;
        let Some(raw) = bytes.get(at..).and_then(|b| b.first_chunk::<4>()) else {
            return false;
        };
        let word = u32::from_le_bytes(*raw);
        match word & 0xfc00_0000 {
            0x1400_0000 => {
                let Some(next) = at.checked_add_signed(branch_offset(word) as isize) else {
                    return false;
                };
                at = next;
            }
            0x9400_0000 => {
                return offset != 0
                    && at.checked_add_signed(branch_offset(word) as isize) != Some(4);
            }
            _ if word >> 16 == 0 => return true,
            _ if word == 0xd503_201f => at += 4,
            _ => return false,
        }
    }
    false
}
