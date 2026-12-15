//! Entry mods redirect a locked function to a declared host import.
use super::{Api, BTreeMap, BoxError, Deserialize, PathBuf, fs};
use crate::mods::check::{LOCK, Lock, WINDOW};
use relift_windows::library::BASE;

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct Mod {
    name: String,
    module: String,
    redirect: Vec<Redirect>,
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct Redirect {
    rva: u32,
    import: String,
}

pub(super) fn resolve(
    paths: &[PathBuf],
    bytes: &[u8],
    api: &Api,
    input: &super::Input,
) -> Result<BTreeMap<u64, usize>, BoxError> {
    let mut out = BTreeMap::new();
    if paths.is_empty() {
        return Ok(out);
    }
    let lock = Lock::parse(&fs::read_to_string(LOCK)?)?;
    let digest = crate::linux::sha_hex(bytes);
    let base = match input {
        super::Input::Pe(_) => BASE,
        super::Input::Elf(p) => p.object.bias,
    };
    for path in paths {
        let m: Mod = toml::from_str(&fs::read_to_string(path)?)?;
        if lock.modules.get(&m.module) != Some(&digest) || m.redirect.is_empty() {
            return Err(format!("{LOCK}: unpinned library or empty mod {}", m.name).into());
        }
        for r in m.redirect {
            let at = format!("{}+{:#x}", m.module, r.rva);
            let index = api
                .imports
                .keys()
                .position(|k| *k == r.import)
                .ok_or_else(|| format!("{at}: undeclared host import {}", r.import))?;
            let window = r
                .rva
                .checked_sub(WINDOW as u32)
                .and_then(|start| {
                    let size = 2 * WINDOW as usize + 4;
                    match input {
                        super::Input::Pe(img) => img.pe.at(start)?.get(..size),
                        super::Input::Elf(p) => {
                            let addr = base.checked_add(u64::from(start))?;
                            if !p.object.is_code(addr) {
                                return None;
                            }
                            p.object.read(addr, size)
                        }
                    }
                })
                .ok_or_else(|| format!("{at}: incomplete entry fingerprint"))?;
            let sha = crate::linux::sha_hex(window);
            let mut sites = lock
                .sites
                .iter()
                .filter(|s| s.mod_name == m.name && s.kind == "entry" && s.at == at);
            if !sites.next().is_some_and(|s| s.sha256 == sha) || sites.next().is_some() {
                return Err(format!("{LOCK}: expected one matching entry for {at}").into());
            }
            if out.insert(base + u64::from(r.rva), index).is_some() {
                return Err(format!("duplicate entry redirect at {at}").into());
            }
        }
    }
    Ok(out)
}
