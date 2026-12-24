//! The byte order of a P ROM.
//!
//! The 68000 sees big-endian words. A native dump stores them as the CPU
//! sees them; a MAME-style dump of a word-swapped ROM stores each word with
//! its two bytes exchanged. The order is told by the `NEO-GEO` signature
//! at `$100`.

/// The signature at `$100` of the program.
pub const SIGNATURE: [u8; 7] = *b"NEO-GEO";
/// Where the signature sits.
pub const SIGNATURE_AT: usize = 0x100;

/// How the words of a P ROM are stored.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ByteOrder {
    /// As the 68000 sees them.
    Native,
    /// Each 16-bit word with its bytes exchanged.
    WordSwapped,
}

impl ByteOrder {
    /// A short name.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            ByteOrder::Native => "native",
            ByteOrder::WordSwapped => "word-swapped",
        }
    }

    /// Whether `p` carries the signature in this order.
    #[must_use]
    pub fn matches(self, p: &[u8]) -> bool {
        let Some(w) = p.get(SIGNATURE_AT..SIGNATURE_AT + 8) else {
            return false;
        };
        match self {
            ByteOrder::Native => w[..7] == SIGNATURE,
            ByteOrder::WordSwapped => (0..7).all(|i| w[i ^ 1] == SIGNATURE[i]),
        }
    }

    /// The order of `p`, by its signature; `None` when neither matches.
    #[must_use]
    pub fn detect(p: &[u8]) -> Option<ByteOrder> {
        [ByteOrder::Native, ByteOrder::WordSwapped]
            .into_iter()
            .find(|o| o.matches(p))
    }
}

/// `p` with every 16-bit word byte-swapped; an odd last byte stays.
#[must_use]
pub fn swap_words(p: &[u8]) -> Vec<u8> {
    let mut v = p.to_vec();
    for w in v.as_chunks_mut::<2>().0 {
        w.swap(0, 1);
    }
    v
}
