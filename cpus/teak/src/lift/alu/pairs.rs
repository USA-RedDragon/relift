use super::*;
impl State<'_> {
    pub(super) fn put_product(&self, n: usize, v: V) {
        self.set([P0, P1][n], self.z(v, 32));
        self.set([PE0, PE1][n], self.field(v, 31, 1));
    }
}
