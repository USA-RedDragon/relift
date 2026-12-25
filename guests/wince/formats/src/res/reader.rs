use super::{Error, Ref};

pub struct Reader<'a> {
    data: &'a [u8],
    pub pos: usize,
    what: &'static str,
}

impl<'a> Reader<'a> {
    pub fn new(data: &'a [u8], what: &'static str) -> Self {
        Self { data, pos: 0, what }
    }

    pub fn at(data: &'a [u8], pos: usize, what: &'static str) -> Self {
        Self { data, pos, what }
    }

    pub fn len(&self) -> usize {
        self.data.len()
    }

    pub fn left(&self) -> usize {
        self.data.len().saturating_sub(self.pos)
    }

    pub fn truncated(&self) -> Error {
        Error::Truncated { what: self.what }
    }

    pub fn malformed(&self, why: &'static str) -> Error {
        Error::Malformed {
            what: self.what,
            why,
        }
    }

    pub fn take(&mut self, n: usize) -> Result<&'a [u8], Error> {
        let end = self.pos.checked_add(n).ok_or_else(|| self.truncated())?;
        let s = self
            .data
            .get(self.pos..end)
            .ok_or_else(|| self.truncated())?;
        self.pos = end;
        Ok(s)
    }

    pub fn skip(&mut self, n: usize) -> Result<(), Error> {
        self.take(n).map(|_| ())
    }

    pub fn u8(&mut self) -> Result<u8, Error> {
        Ok(self.take(1)?[0])
    }

    pub fn u16(&mut self) -> Result<u16, Error> {
        let b = self.take(2)?;
        Ok(u16::from_le_bytes([b[0], b[1]]))
    }

    pub fn i16(&mut self) -> Result<i16, Error> {
        let b = self.take(2)?;
        Ok(i16::from_le_bytes([b[0], b[1]]))
    }

    pub fn u32(&mut self) -> Result<u32, Error> {
        let b = self.take(4)?;
        Ok(u32::from_le_bytes([b[0], b[1], b[2], b[3]]))
    }

    pub fn i32(&mut self) -> Result<i32, Error> {
        let b = self.take(4)?;
        Ok(i32::from_le_bytes([b[0], b[1], b[2], b[3]]))
    }

    pub fn align(&mut self, to: usize) -> Result<(), Error> {
        let rem = self.pos % to;
        if rem != 0 {
            self.skip(to - rem)?;
        }
        Ok(())
    }

    pub fn peek_u16(&self) -> Option<u16> {
        let b = self.data.get(self.pos..self.pos.checked_add(2)?)?;
        Some(u16::from_le_bytes([b[0], b[1]]))
    }

    pub fn wstr(&mut self) -> Result<String, Error> {
        let mut units = Vec::new();
        loop {
            let u = self.u16()?;
            if u == 0 {
                break;
            }
            units.push(u);
        }
        self.decode(&units)
    }

    pub fn wstr_counted(&mut self, units: usize) -> Result<String, Error> {
        let b = self.take(units.checked_mul(2).ok_or_else(|| self.truncated())?)?;
        let v: Vec<u16> = b
            .as_chunks::<2>()
            .0
            .iter()
            .map(|c| u16::from_le_bytes([c[0], c[1]]))
            .collect();
        self.decode(&v)
    }

    fn decode(&self, units: &[u16]) -> Result<String, Error> {
        String::from_utf16(units).map_err(|_| self.malformed("text is not valid UTF-16"))
    }

    pub fn name_or_ordinal(&mut self) -> Result<Ref, Error> {
        match self.peek_u16().ok_or_else(|| self.truncated())? {
            0 => {
                self.skip(2)?;
                Ok(Ref::None)
            }
            0xFFFF => {
                self.skip(2)?;
                Ok(Ref::Id(self.u16()?))
            }
            _ => Ok(Ref::Name(self.wstr()?)),
        }
    }
}
