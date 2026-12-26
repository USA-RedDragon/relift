//! A data fork holding PEF containers: a single container at offset 0, or
//! several (a "fat" fork) found through the `cfrg` resource's data-fork
//! members.

use crate::cfrg::{Cfrg, Location};
use crate::error::{Error, Result};
use crate::pef::{self, Container};

/// A container found in a data fork.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Found {
    /// The `cfrg` member it came from, or `None` for a bare fork.
    pub member: Option<usize>,
    /// The member's fragment name.
    pub name: Option<String>,
    /// Its offset in the fork.
    pub offset: usize,
    /// Its length in the fork.
    pub len: usize,
    /// The parsed container.
    pub container: Container,
}

/// The containers of `fork`: through `cfrg` when given, else the single
/// container at offset 0.
///
/// # Errors
///
/// A data-fork member's range is outside the fork, or does not hold a PEF
/// container; without `cfrg`, the fork does not start with one.
pub fn containers(fork: &[u8], cfrg: Option<&Cfrg>) -> Result<Vec<Found>> {
    let Some(cfrg) = cfrg else {
        let container = Container::parse(fork)?;
        return Ok(vec![Found {
            member: None,
            name: None,
            offset: 0,
            len: fork.len(),
            container,
        }]);
    };
    let mut out = Vec::new();
    for (i, m) in cfrg.members.iter().enumerate() {
        if m.location != Location::DataFork {
            continue;
        }
        let Some(bytes) = m.data(fork)? else {
            continue;
        };
        if !pef::is_pef(bytes) {
            return Err(Error::Malformed(format!(
                "cfrg member {i} ({}) at {:#x} is not a PEF container",
                m.name, m.offset
            )));
        }
        out.push(Found {
            member: Some(i),
            name: Some(m.name.clone()),
            offset: m.offset as usize,
            len: bytes.len(),
            container: Container::parse(bytes)?,
        });
    }
    Ok(out)
}
