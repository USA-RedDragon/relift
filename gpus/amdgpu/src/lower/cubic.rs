//! Shared bucket lookup for sparse signed corrections to fixed-point cubics.

use super::tx::Tx;
use super::{LOGEXP_BINDING, LOGEXP_SET, LOGEXP_WORDS, Stage};
use relift_gpu_nv::spirv::op;

#[derive(Clone, Copy)]
pub(super) enum LogExpTable {
    Private(u32),
    Pixel { id: u32, base: u32 },
}

impl LogExpTable {
    pub(super) fn offset(self, index: u32) -> u32 {
        match self {
            Self::Private(_) => index,
            Self::Pixel { base, .. } => base + index,
        }
    }

    pub(super) fn load(self, t: &mut Tx, index: u32) -> u32 {
        match self {
            Self::Private(id) => t.m.table_load(id, index),
            Self::Pixel { id, .. } => t.ps5_table_word(id, index),
        }
    }
}

impl Tx {
    pub(super) fn logexp_table(
        &mut self,
        name: &'static str,
        words: &[u32],
        base: u32,
    ) -> LogExpTable {
        if self.kat || self.stage != Stage::Pixel {
            return LogExpTable::Private(self.table(name, || words.to_vec()));
        }
        let id = self.pixel_math_table();
        LogExpTable::Pixel { id, base }
    }

    pub(super) fn pixel_math_table(&mut self) -> u32 {
        if let Some(&id) = self.tables.get("ps5-logexp") {
            id
        } else {
            let words = if self.gfx_trig {
                super::GFX_TRIG_WORDS
            } else if self.pixel_rsq {
                LOGEXP_WORDS + super::PS5_RSQ_TABLE_WORDS
            } else {
                LOGEXP_WORDS
            };
            let id = self.readonly_words(LOGEXP_SET, LOGEXP_BINDING, words);
            self.tables.insert("ps5-logexp", id);
            id
        }
    }

    /// `gen/probes.py` places each correction once. A tag holds the low
    /// twelve key bits, probe number and sign. Bit 14 excludes empty slots.
    /// For a given suffix and probe, the bucket recovers the high part
    /// uniquely: LOG keys are below 0x880000 and EXP keys below 0x1000000,
    /// so the high part is strictly smaller than the respective modulus.
    pub(super) fn cubic_probes(
        &mut self,
        table: LogExpTable,
        first: u32,
        buckets: u32,
        key: u32,
    ) -> u32 {
        let low = self.opk(op::BITWISE_AND, key, 4095);
        let high = self.opk(op::SHIFT_RIGHT_LOGICAL, key, 12);
        let mut delta = self.cu(0);
        let salts = [0x9e37_79b1, 0x85eb_ca77, 0xc2b2_ae3d];
        for (choice, multiplier) in salts.into_iter().enumerate() {
            let mix = self.opk(op::I_MUL, low, multiplier);
            let mix = self.opk(op::SHIFT_RIGHT_LOGICAL, mix, 20);
            let bucket = self.op(op::I_ADD, high, mix);
            let bucket = self.opk(op::U_MOD, bucket, buckets);
            let index = self.opk(op::I_ADD, bucket, table.offset(first));
            let pair = table.load(self, index);
            let tag = self.opk(op::BITWISE_OR, low, (choice as u32) << 12);
            let lo = self.opk(op::BITWISE_AND, pair, 65535);
            let hi = self.opk(op::SHIFT_RIGHT_LOGICAL, pair, 16);
            for half in [lo, hi] {
                let key = self.opk(op::BITWISE_AND, half, 32767);
                let hit = self.test(op::I_EQUAL, key, tag);
                let up = self.testk(op::U_GREATER_THAN_EQUAL, half, 32768);
                let sign = self.selk(up, 1, u32::MAX);
                delta = self.sel(hit, sign, delta);
            }
        }
        delta
    }

    fn cubic_pair(&mut self, load: impl Fn(&mut Self, u32) -> u32, offset: u32, index: u32) -> u32 {
        let word = self.opk(op::SHIFT_RIGHT_LOGICAL, index, 1);
        let word = self.opk(op::I_ADD, word, offset);
        let pair = load(self, word);
        let shift = self.opk(op::BITWISE_AND, index, 1);
        let shift = self.opk(op::I_MUL, shift, 16);
        let half = self.op(op::SHIFT_RIGHT_LOGICAL, pair, shift);
        self.opk(op::BITWISE_AND, half, 65535)
    }

    /// Each bucket contains at most 256 sorted (low 15 bits, sign) pairs.
    pub(super) fn cubic_correction(
        &mut self,
        table: u32,
        first: u32,
        buckets: u32,
        key: u32,
    ) -> u32 {
        self.cubic_lookup(|t, i| t.m.table_load(table, i), first, buckets, key)
    }

    pub(super) fn cubic_lookup(
        &mut self,
        load: impl Fn(&mut Self, u32) -> u32 + Copy,
        first: u32,
        buckets: u32,
        key: u32,
    ) -> u32 {
        let high = self.opk(op::SHIFT_RIGHT_LOGICAL, key, 15);
        let index = self.opk(op::I_ADD, high, first);
        let bounds = load(self, index);
        let present = self.testk(op::I_NOT_EQUAL, bounds, u32::MAX);
        let zero = self.cu(0);
        let bounds = self.sel(present, bounds, zero);
        let mut index = self.opk(op::BITWISE_AND, bounds, 65535);
        let end = self.opk(op::SHIFT_RIGHT_LOGICAL, bounds, 16);
        let low = self.opk(op::BITWISE_AND, key, 32767);
        let offset = first + buckets;
        for bit in (0..8).rev() {
            let next = self.opk(op::I_ADD, index, 1 << bit);
            let small = self.test(op::U_LESS_THAN, next, end);
            let next = self.sel(small, next, end);
            let pair = self.cubic_pair(load, offset, next);
            let candidate = self.opk(op::SHIFT_RIGHT_LOGICAL, pair, 1);
            let take = self.test(op::U_LESS_THAN_EQUAL, candidate, low);
            index = self.sel(take, next, index);
        }
        let pair = self.cubic_pair(load, offset, index);
        let candidate = self.opk(op::SHIFT_RIGHT_LOGICAL, pair, 1);
        let hit = self.test(op::I_EQUAL, candidate, low);
        let hit = self.and_b(hit, present);
        let up = self.opk(op::BITWISE_AND, pair, 1);
        let up = self.nz(up);
        let delta = self.selk(up, 1, u32::MAX);
        self.sel(hit, delta, zero)
    }
}
