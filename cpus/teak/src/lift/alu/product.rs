use super::*;
impl State<'_> {
    pub(super) fn sat_bus(&self, reg: Reg) -> V {
        let v = self.get(reg);
        let limit = self.sel(
            self.bit(v, 39),
            self.wide(0xffffffff80000000),
            self.wide(0x7fffffff),
        );
        self.sel(
            self.or(self.bit(self.get(M0), 0), self.eq(v, self.sx(v, 32, 64))),
            v,
            limit,
        )
    }
}
