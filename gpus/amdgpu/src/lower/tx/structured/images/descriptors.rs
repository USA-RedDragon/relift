use super::{FrozenLoad, Res, stop};

#[derive(Clone, Copy)]
pub(super) struct Descriptors([Option<FrozenLoad>; 128]);

impl Descriptors {
    pub(super) fn new() -> Self {
        Self([None; 128])
    }

    pub(super) fn load(&mut self, load: FrozenLoad) {
        self.0[load.dst as usize..(load.dst + load.words) as usize].fill(Some(load));
    }

    pub(super) fn meet(&mut self, other: Self) {
        for (word, old) in self.0.iter_mut().zip(other.0) {
            if *word != old {
                *word = None;
            }
        }
    }

    pub(super) fn slot(&self, base: u32, width: u32) -> Res<u32> {
        let span = self.0.get(base as usize..(base + width) as usize);
        if let Some(words) = span
            && let Some(load) = words[0]
            && words.iter().all(|word| *word == Some(load))
        {
            return Ok(load.offset + base - load.dst);
        }
        Err(stop(
            "image needs one frozen descriptor or sampler span on every path",
        ))
    }
}
