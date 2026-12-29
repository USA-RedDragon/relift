//! Restricted, ordered proof of a Sub CDC load. Successful checks on the
//! frozen decoder select one Mode 1 sector and ring position. No timing
//! assumptions or guesses about addresses found in the disc are needed.

use std::collections::BTreeMap;

use relift_discover::loaded::{LoadRange, LoadSite, RamAddress};

use crate::arch::{PRG_RAM_LEN, SP_BASE};

const SECTOR: u64 = 2048;
const SELECT: u16 = 0x8004;
const DATA: u16 = 0x8006;

fn prg(addr: u32) -> RamAddress {
    RamAddress {
        cpu: 1,
        memory: 0,
        mode: 0,
        addr: u64::from(addr),
    }
}

fn sector_lba(head: [u8; 4]) -> Option<u64> {
    fn bcd(n: u8) -> Option<u64> {
        (n >> 4 < 10 && n & 15 < 10).then_some(u64::from((n >> 4) * 10 + (n & 15)))
    }
    let [minute, second, frame, 1] = head else {
        return None;
    };
    let (minute, second, frame) = (bcd(minute)?, bcd(second)?, bcd(frame)?);
    (second < 60 && frame < 75).then_some(())?;
    ((minute * 60 + second) * 75 + frame).checked_sub(150)
}

#[derive(Default)]
struct Cdc {
    index: Option<u8>,
    destination: u8,
    address: Option<u32>,
    transfer_on: bool,
    reset: bool,
    status_cleared: bool,
    decoder_writes: bool,
    ready_seen: bool,
    frozen: bool,
    decoder_head: bool,
    checks: [Option<u8>; 6],
    dma_regs: [Option<u8>; 4],
    pending: Option<LoadRange<()>>,
    complete: bool,
}

impl Cdc {
    fn next_index(&mut self) -> Option<u8> {
        let i = self.index?;
        if i != 0 {
            self.index = Some((i + 1) & 15);
        }
        Some(i)
    }

    fn select(&mut self, word: u16) {
        self.index = Some(word as u8 & 15);
        self.destination = ((word >> 8) & 7) as u8;
    }

    fn write(&mut self, pc: u32, addr: u16, value: u16) -> Option<()> {
        if self.pending.is_some() && !(0x8020..=0x802e).contains(&addr) {
            return None;
        }
        match addr {
            SELECT => self.select(value),
            DATA => match self.next_index()? {
                1 => self.transfer_on = value & 2 != 0,
                n @ 2..=5 => self.dma_regs[usize::from(n - 2)] = Some(value as u8),
                6 if self.destination == 5 && self.transfer_on && self.frozen => {
                    self.pending = Some(self.load(pc)?);
                    self.complete = false;
                }
                10 if self.reset && self.status_cleared && value == 0x84 => {
                    self.decoder_writes = true;
                    self.ready_seen = false;
                    self.frozen = false;
                    self.checks.fill(None);
                }
                10 if value == 0 && self.ready_seen => {
                    self.decoder_writes = false;
                    self.frozen = true;
                }
                11 if value == 0 => self.decoder_head = true,
                12 | 13 if self.reset && !self.decoder_writes && !self.ready_seen => (),
                15 => {
                    *self = Self {
                        reset: true,
                        ..Self::default()
                    };
                }
                _ => return None,
            },
            0x800a => self.address = Some(u32::from(value) * 8),
            0x8020..=0x802e | 0x8042..=0x804a => (),
            _ => return None,
        }
        Some(())
    }

    fn load(&self, pc: u32) -> Option<LoadRange<()>> {
        let [Some(a), Some(b), Some(c), Some(d), Some(lo), Some(hi)] = self.checks else {
            return None;
        };
        let sector = sector_lba([a, b, c, d])?;
        let [Some(nl), Some(nh), Some(sl), Some(sh)] = self.dma_regs else {
            return None;
        };
        let size = u64::from(u16::from_le_bytes([nl, nh & 15])) + 1;
        let skip =
            u64::from(u16::from_le_bytes([sl, sh]).wrapping_sub(u16::from_le_bytes([lo, hi])))
                .checked_sub(4)?;
        let dest = self.address?;
        if (lo | sl) & 1 != 0
            || size & 1 != 0
            || skip + size > SECTOR
            || u64::from(dest) + size > u64::from(PRG_RAM_LEN)
        {
            return None;
        }
        LoadRange::new(
            LoadSite {
                cpu: 1,
                mode: 0,
                pc: u64::from(pc),
            },
            (),
            sector * SECTOR + skip,
            prg(dest),
            size,
        )
    }
}

struct Path<'a> {
    image: &'a [u8],
    known: &'a BTreeMap<u32, u8>,
}

impl Path<'_> {
    fn words<const N: usize>(&self, pc: u32) -> Option<[u16; N]> {
        let from = pc.checked_sub(SP_BASE)? as usize;
        let words = self.image.get(from..from + N * 2)?.as_chunks::<2>().0;
        Some(std::array::from_fn(|i| u16::from_be_bytes(words[i])))
    }

    fn step(&self, pc: u32) -> Option<u32> {
        Some(pc + u32::from(*self.known.get(&pc)?))
    }

    fn path(&self, mut pc: u32) -> Option<(LoadRange<()>, u32)> {
        let mut cdc = Cdc::default();
        for _ in 0..1024 {
            let next = self.step(pc)?;
            let [op] = self.words::<1>(pc)?;
            match op {
                0x31fc => {
                    let [_, value, addr] = self.words(pc)?;
                    if (value, addr) == (15, SELECT) && cdc.decoder_writes {
                        let [load, data, bit, seven, branch] = self.words(next)?;
                        let reg = (load >> 9) & 7;
                        if load & 0xf1ff == 0x3038
                            && data == DATA
                            && bit == (0x0800 | reg)
                            && seven == 7
                            && branch == 0x66f0
                        {
                            cdc.ready_seen = true;
                            pc = next + 10;
                            continue;
                        }
                    }
                    cdc.write(pc, addr, value)?;
                }
                op if op & 0xf1ff == 0x3038 => {
                    let [_, addr] = self.words(pc)?;
                    if addr != DATA {
                        return None;
                    }
                    let index = cdc.next_index()?;
                    if index == 15 && !cdc.decoder_writes && cdc.reset {
                        cdc.status_cleared = true;
                    } else if (4..=9).contains(&index) && cdc.frozen && cdc.decoder_head {
                        let [cmp, imm, branch] = self.words(next)?;
                        if cmp != (0x0c00 | (op >> 9) & 7) || branch != 0x66fe {
                            return None;
                        }
                        cdc.checks[usize::from(index - 4)] = Some(imm as u8);
                        pc = next + 6;
                        continue;
                    } else {
                        return None;
                    }
                }
                0x4a78
                    if self.words::<3>(pc)? == [0x4a78, SELECT, 0x6afa]
                        && cdc.pending.is_some() =>
                {
                    cdc.complete = true;
                    pc = next + 2;
                    continue;
                }
                0x0c78 if cdc.complete && self.words::<1>(next)? == [0x66fe] => {
                    pc = next + 2;
                    continue;
                }
                0x4eb8 | 0x4ef8 | 0x4eb9 | 0x4ef9 => {
                    let dest = if op & 1 == 0 {
                        let [_, low] = self.words(pc)?;
                        (i32::from(low as i16) as u32) & 0xff_ffff
                    } else {
                        let [_, hi, low] = self.words(pc)?;
                        (u32::from(hi & 0xff) << 16) | u32::from(low)
                    };
                    if cdc.complete && dest & 1 == 0 {
                        let load = cdc.pending?;
                        load.entered_at(prg(dest))?;
                        return Some((load, dest));
                    }
                    if matches!(op, 0x4ef8 | 0x4ef9) {
                        pc = dest;
                        continue;
                    }
                    return None;
                }
                _ => return None,
            }
            pc = next;
        }
        None
    }
}

pub(crate) fn discover(
    sp: &[u8],
    known: &BTreeMap<u32, u8>,
    roots: &[u32],
) -> Vec<(LoadRange<()>, u32)> {
    let path = Path { image: sp, known };
    let mut proven: Vec<_> = roots.iter().filter_map(|&pc| path.path(pc)).collect();
    proven.sort_unstable_by_key(|&(load, entry)| (load.destination(), load, entry));
    proven.dedup();
    if proven.windows(2).any(|pair| pair[0].0.overlaps(&pair[1].0)) {
        return Vec::new();
    }
    proven
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn frozen_mode_one_load_binds_only_whole_cooked_words() {
        let mut cdc = Cdc {
            address: Some(0x7000),
            checks: [0, 2, 8, 1, 0x30, 9].map(Some),
            dma_regs: [7, 0, 0x34, 9].map(Some),
            ..Cdc::default()
        };
        let load = cdc.load(0x6200).unwrap();
        assert_eq!(load.source_range(), 0x4000..0x4008);
        assert!(load.entered_at(prg(0x7000)).is_some());
        for (len, source) in [(6, 0x34), (7, 0x33), (7, 0x35)] {
            cdc.dma_regs = [len, 0, source, 9].map(Some);
            assert!(cdc.load(0x6200).is_none());
        }
        cdc.dma_regs = [7, 0, 0x34, 9].map(Some);
        cdc.checks[3] = Some(2);
        assert!(cdc.load(0x6200).is_none());
    }
}
