//! The standard category block at the start of an app info block
//! (`AppInfoType`): the renamed flags, 16 names of 16 bytes, 16 unique ids,
//! the last unique id and a pad byte, 276 bytes in all.

use crate::error::{Error, Result};
use crate::header::{be16, latin1};

/// Number of categories.
pub const CATEGORIES: usize = 16;
/// Length of one category name, NUL included.
pub const NAME_LEN: usize = 16;
/// Length of the category block.
pub const LEN: usize = 2 + CATEGORIES * NAME_LEN + CATEGORIES + 2;

/// The category block.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct CategoryInfo {
    /// One bit per category whose name the user changed (bit 0 is category 0).
    pub renamed: u16,
    /// The names as stored: NUL-terminated Latin-1, padded.
    pub names: [[u8; NAME_LEN]; CATEGORIES],
    /// The unique id of each category.
    pub ids: [u8; CATEGORIES],
    /// The last unique id handed out.
    pub last_unique_id: u8,
    /// The pad byte.
    pub pad: u8,
}

impl CategoryInfo {
    /// coverage: palm/formats appinfo.categories
    ///
    /// Read the block at the start of `app_info`; the rest is the
    /// application's own.
    ///
    /// # Errors
    ///
    /// `app_info` is shorter than 276 bytes.
    pub fn parse(app_info: &[u8]) -> Result<(CategoryInfo, &[u8])> {
        if app_info.len() < LEN {
            return Err(Error::CategoryTooShort(app_info.len()));
        }
        let mut names = [[0u8; NAME_LEN]; CATEGORIES];
        for (i, n) in names.iter_mut().enumerate() {
            n.copy_from_slice(&app_info[2 + i * NAME_LEN..2 + (i + 1) * NAME_LEN]);
        }
        let at = 2 + CATEGORIES * NAME_LEN;
        let mut ids = [0u8; CATEGORIES];
        ids.copy_from_slice(&app_info[at..at + CATEGORIES]);
        Ok((
            CategoryInfo {
                renamed: be16(app_info, 0),
                names,
                ids,
                last_unique_id: app_info[at + CATEGORIES],
                pad: app_info[at + CATEGORIES + 1],
            },
            &app_info[LEN..],
        ))
    }

    /// A block with `names` (at most 16, each cut to 15 bytes), ids 0..16
    /// and nothing renamed.
    #[must_use]
    pub fn with_names(names: &[&str]) -> CategoryInfo {
        let mut n = [[0u8; NAME_LEN]; CATEGORIES];
        for (d, s) in n.iter_mut().zip(names) {
            for (b, c) in d.iter_mut().take(NAME_LEN - 1).zip(s.chars()) {
                *b = u8::try_from(u32::from(c)).unwrap_or(b'?');
            }
        }
        let mut ids = [0u8; CATEGORIES];
        for (i, id) in ids.iter_mut().enumerate() {
            *id = i as u8;
        }
        CategoryInfo {
            renamed: 0,
            names: n,
            ids,
            last_unique_id: (CATEGORIES - 1) as u8,
            pad: 0,
        }
    }

    /// The name of category `i`, decoded from Latin-1.
    #[must_use]
    pub fn name(&self, i: usize) -> String {
        self.names.get(i).map(|n| latin1(n)).unwrap_or_default()
    }

    /// The 276 bytes of the block.
    #[must_use]
    pub fn to_bytes(&self) -> Vec<u8> {
        let mut out = Vec::with_capacity(LEN);
        out.extend_from_slice(&self.renamed.to_be_bytes());
        for n in &self.names {
            out.extend_from_slice(n);
        }
        out.extend_from_slice(&self.ids);
        out.push(self.last_unique_id);
        out.push(self.pad);
        out
    }
}
