//! A bounds-checked cursor over a resource payload.

use crate::error::{Error, Result};

/// A cursor that fails with [`Error::BadPayload`] instead of panicking.
pub(crate) struct Reader<'a> {
    pub(crate) b: &'a [u8],
    pub(crate) at: usize,
    pub(crate) kind: &'static str,
}

impl<'a> Reader<'a> {
    pub(crate) fn new(b: &'a [u8], kind: &'static str) -> Reader<'a> {
        Reader { b, at: 0, kind }
    }

    pub(crate) fn fail(&self, what: &'static str) -> Error {
        Error::BadPayload {
            kind: self.kind,
            what,
        }
    }

    pub(crate) fn bytes(&mut self, n: usize) -> Result<&'a [u8]> {
        let end = self
            .at
            .checked_add(n)
            .ok_or_else(|| self.fail("truncated"))?;
        let s = self
            .b
            .get(self.at..end)
            .ok_or_else(|| self.fail("truncated"))?;
        self.at = end;
        Ok(s)
    }

    pub(crate) fn u8(&mut self) -> Result<u8> {
        Ok(self.bytes(1)?[0])
    }

    pub(crate) fn u16(&mut self) -> Result<u16> {
        let s = self.bytes(2)?;
        Ok(u16::from_le_bytes([s[0], s[1]]))
    }

    pub(crate) fn u32(&mut self) -> Result<u32> {
        let s = self.bytes(4)?;
        Ok(u32::from_le_bytes([s[0], s[1], s[2], s[3]]))
    }

    pub(crate) fn sz(&mut self) -> Result<Vec<u8>> {
        let rest = self.b.get(self.at..).unwrap_or_default();
        let n = rest
            .iter()
            .position(|&c| c == 0)
            .ok_or_else(|| self.fail("unterminated string"))?;
        self.at += n + 1;
        Ok(rest[..n].to_vec())
    }
}

pub(crate) fn sz_at(kind: &'static str, b: &[u8], at: usize) -> Result<Vec<u8>> {
    let mut r = Reader::new(b, kind);
    r.at = at;
    r.sz()
}
