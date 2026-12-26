use crate::error::Error;

/// Sectors between the start of the disc and logical sector 0.
pub const LEAD_IN: u32 = 150;

/// Minute, second, frame address; 75 frames a second.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Msf {
    pub minute: u8,
    pub second: u8,
    pub frame: u8,
}

impl Msf {
    /// The address of a logical sector, counted from the 150-sector lead-in.
    pub fn from_lba(lba: u32) -> Msf {
        Msf::from_absolute(lba + LEAD_IN)
    }

    /// The address of an absolute frame count with no lead-in offset.
    pub fn from_absolute(frames: u32) -> Msf {
        Msf {
            minute: (frames / (75 * 60)) as u8,
            second: (frames / 75 % 60) as u8,
            frame: (frames % 75) as u8,
        }
    }

    /// Frames from the start of the disc, lead-in included.
    pub fn absolute(self) -> u32 {
        (self.minute as u32 * 60 + self.second as u32) * 75 + self.frame as u32
    }

    /// The logical sector, or `None` inside the lead-in.
    pub fn to_lba(self) -> Option<u32> {
        self.absolute().checked_sub(LEAD_IN)
    }

    /// Parses `mm:ss:ff`.
    pub fn parse(text: &str) -> Result<Msf, Error> {
        let mut it = text.trim().split(':');
        let mut next = || -> Result<u8, Error> {
            it.next()
                .and_then(|p| p.trim().parse::<u8>().ok())
                .ok_or_else(|| Error::Cue(format!("bad time {text}")))
        };
        let m = Msf {
            minute: next()?,
            second: next()?,
            frame: next()?,
        };
        if m.second >= 60 || m.frame >= 75 {
            return Err(Error::Cue(format!("bad time {text}")));
        }
        Ok(m)
    }

    /// The three bytes as binary-coded decimal, as in a sector header.
    pub fn bcd(self) -> [u8; 3] {
        let b = |v: u8| (v / 10) << 4 | (v % 10);
        [b(self.minute), b(self.second), b(self.frame)]
    }
}

impl std::fmt::Display for Msf {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(f, "{:02}:{:02}:{:02}", self.minute, self.second, self.frame)
    }
}
