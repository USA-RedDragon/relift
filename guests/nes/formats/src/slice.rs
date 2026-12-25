//! A byte range of the image.

use std::ops::Range;

/// A range of the file: where it starts and how long it is.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Slice {
    /// Offset of the first byte in the file.
    pub offset: usize,
    /// Length in bytes.
    pub len: usize,
}

impl Slice {
    /// The range as indices into the file.
    #[must_use]
    pub fn range(self) -> Range<usize> {
        self.offset..self.offset + self.len
    }

    /// The bytes of `image` this range names.
    ///
    /// # Panics
    ///
    /// `image` is not the file the range was read from.
    #[must_use]
    pub fn of(self, image: &[u8]) -> &[u8] {
        &image[self.range()]
    }
}
