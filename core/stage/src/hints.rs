//! Code roots shared by the report reader and guest stages.

use crate::{BoxError, RootModule};

/// The source of a ROM instruction at a guest address.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord, Hash)]
pub enum Bank {
    /// The zero-based bank selected in the switchable window.
    Selected(u32),
    /// The last bank in the fixed window, with no known selection elsewhere.
    Fixed,
}

impl std::fmt::Display for Bank {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            Self::Selected(n) => write!(f, "{n}"),
            Self::Fixed => f.write_str("fixed"),
        }
    }
}

impl std::str::FromStr for Bank {
    type Err = &'static str;
    fn from_str(s: &str) -> Result<Self, Self::Err> {
        match s {
            "fixed" => Ok(Self::Fixed),
            _ => s
                .parse::<u32>()
                .map(Self::Selected)
                .map_err(|_| "a bank must be a number or fixed"),
        }
    }
}

/// One code address to lift as an additional root.
#[derive(Clone, Debug, PartialEq, Eq, PartialOrd, Ord, Hash)]
pub struct Hint {
    /// The module name, as `modules.toml` gives it.
    pub module: String,
    /// The offset from the module's load address.
    pub offset: u64,
    /// Which bank supplied the code, for modules with banked ROM.
    pub bank: Option<Bank>,
}

impl Hint {
    /// The entry text, including the bank when present.
    pub fn text(&self) -> String {
        let mut text = format!("{}+{:#x}", self.module, self.offset);
        if let Some(bank) = self.bank {
            text.push_str(&format!("@{bank}"));
        }
        text
    }

    /// Parses `<module>+0x<offset>` with an optional `@<bank>` or `@fixed`.
    ///
    /// # Errors
    ///
    /// Text of another shape.
    pub fn parse(s: &str) -> Result<Hint, BoxError> {
        let (module, off) = s
            .rsplit_once('+')
            .ok_or_else(|| format!("hint {s:?} is not <module>+0x<offset>"))?;
        let (off, bank) = match off.split_once('@') {
            None => (off, None),
            Some((off, name)) => (off, Some(name.parse::<Bank>()?)),
        };
        let hex = off
            .strip_prefix("0x")
            .ok_or_else(|| format!("hint {s:?}: the offset needs a 0x prefix"))?;
        let offset =
            u64::from_str_radix(hex, 16).map_err(|e| format!("hint {s:?}: bad offset: {e}"))?;
        if module.is_empty() {
            return Err(format!("hint {s:?} names no module").into());
        }
        Ok(Hint {
            module: module.to_string(),
            offset,
            bank,
        })
    }
}

/// A raw cartridge with one switchable window and its last bank fixed.
pub struct BankLayout {
    /// File under the project's import directory.
    pub file: &'static str,
    /// Guest address at module offset zero, the start of the switchable window.
    pub base: u64,
    /// Guest address of the fixed window.
    pub fixed: u64,
    /// Bytes per bank and per window.
    pub size: u64,
    /// Most banks the machine can select.
    pub limit: u32,
    /// Whether the guest accepts this cartridge, including any mirrored short image.
    pub accepts: fn(&[u8]) -> bool,
}

impl RootModule {
    /// Guest address and source of a hint for this banked module.
    ///
    /// # Errors
    ///
    /// The hint cannot name one byte of the validated cartridge.
    pub fn banked_root(&self, hint: &Hint, len: u64) -> Result<(u64, Bank), BoxError> {
        let layout = self.banks.as_ref().ok_or("This module has no banks.")?;
        let bank = hint.bank.ok_or_else(|| {
            format!(
                "Hint {} needs a bank; use {}+0x<offset>@<number> or {}+0x<offset>@fixed.",
                hint.text(),
                self.module,
                self.module
            )
        })?;
        if hint.module == self.module
            && let Some(addr) = layout.base.checked_add(hint.offset)
            && layout.rom_offset(addr, bank, len).is_some()
        {
            return Ok((addr, bank));
        }
        Err(format!("Hint {} does not point into this cartridge.", hint.text()).into())
    }
}

impl BankLayout {
    /// The physical byte in a validated image, never a wrapped bank number.
    pub fn rom_offset(&self, address: u64, bank: Bank, len: u64) -> Option<u64> {
        if len == 0 || self.size == 0 {
            return None;
        }
        let count = len.div_ceil(self.size);
        if count > u64::from(self.limit) {
            return None;
        }
        let (start, index) = match bank {
            Bank::Fixed => (self.fixed, count - 1),
            Bank::Selected(n) if u64::from(n) < count => (self.base, u64::from(n)),
            Bank::Selected(_) => return None,
        };
        let off = address.checked_sub(start)?;
        if off >= self.size {
            return None;
        }
        let pos = index.checked_mul(self.size)?.checked_add(off)?;
        if len < self.size {
            Some(pos % len)
        } else {
            (pos < len).then_some(pos)
        }
    }
}
