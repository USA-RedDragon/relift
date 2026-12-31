//! RDNA 2 §7.1: VCC in SDATA is register data. PIX1 verifies actual
//! addresses at issue, so a ready data pair may also supply the base.
use super::super::Tx;
use super::{Facts, Inst, Options, Register, RegisterAccess, Res, stop};

impl Facts {
    /// Check all pre-write operands even for a self-replacing pointer.
    /// The common issue path checks pending writes, defines data, and
    /// invalidates overlapping coverage, vote and predicate facts.
    pub(super) fn live_smem(
        &mut self,
        i: &Inst,
        options: &Options,
        row: &RegisterAccess,
    ) -> Res<()> {
        if self.retired {
            return Err(stop("PIX1 scalar after retirement"));
        }
        for &src in &row.read {
            let Register::Scalar(r @ 0..=107) = src else {
                return Err(stop("PIX1 invalid read operand"));
            };
            self.source(r)?;
        }
        let (dst, words) = Tx::pixel_snapshot_span(i)?;
        if !row
            .write
            .iter()
            .copied()
            .eq((dst..dst + words).map(Register::Scalar))
        {
            return Err(stop("PIX1 scalar span"));
        }
        self.issue(i, options)?;
        if options.wave64 && words == 1 && dst >= 106 {
            let sibling = 1u128 << (dst ^ 1);
            if self.pending & sibling != 0 {
                return Err(stop("PIX1 pending VCC sibling"));
            }
            self.scalar &= !sibling;
        }
        Ok(())
    }
}
