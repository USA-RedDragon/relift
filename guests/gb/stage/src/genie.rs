use std::collections::{BTreeMap, BTreeSet};

use relift_gb_formats::{Cartridge, MapperKind, banks::ROM_BANK_SIZE};

#[derive(Clone, Copy, Debug, Eq, Ord, PartialEq, PartialOrd)]
struct Code {
    address: u16,
    value: u8,
    guard: Option<u8>,
}

fn decode(raw: &str) -> Option<Code> {
    let bytes = raw.as_bytes();
    let digits = match bytes {
        [a, b, c, b'-', d, e, f] => [*a, *b, *c, *d, *e, *f, b'0', b'0', b'0'],
        [a, b, c, b'-', d, e, f, b'-', g, h, i] => [*a, *b, *c, *d, *e, *f, *g, *h, *i],
        _ => return None,
    };
    let mut hex = [0; 9];
    for (digit, byte) in hex.iter_mut().zip(digits) {
        *digit = u8::try_from(char::from(byte).to_digit(16)?).ok()?;
    }
    let [a, b, c, d, e, f, g, _, i] = hex;
    Some(Code {
        address: u16::from_be_bytes([(f ^ 15) << 4 | c, d << 4 | e]),
        value: a << 4 | b,
        guard: (bytes.len() == 11).then(|| (g << 4 | i).rotate_right(2) ^ 0xBA),
    })
}

fn codes(project: &toml::Table) -> Result<BTreeMap<Code, &str>, String> {
    let mut unique = BTreeMap::new();
    let mut ids = BTreeSet::new();
    let Some(gb) = project.get("gb") else {
        return Ok(unique);
    };
    let gb = gb.as_table().ok_or("[gb] must be a table")?;
    if let Some(key) = gb.keys().find(|key| key.as_str() != "cheat") {
        return Err(format!("[gb] has an unknown key: {key}"));
    }
    let Some(items) = gb.get("cheat") else {
        return Ok(unique);
    };
    let items = items
        .as_array()
        .ok_or("gb.cheat must be an array of tables")?;
    for (index, item) in items.iter().enumerate() {
        let label = format!("gb.cheat entry {}", index + 1);
        let item = item
            .as_table()
            .ok_or_else(|| format!("{label} must be a table"))?;
        if let Some(key) = item
            .keys()
            .find(|key| !matches!(key.as_str(), "id" | "format" | "code"))
        {
            return Err(format!("{label} has an unknown key: {key}"));
        }
        let text = |key| {
            item.get(key)
                .and_then(toml::Value::as_str)
                .ok_or_else(|| format!("{label} requires a string `{key}`"))
        };
        let id = text("id")?;
        if id.is_empty()
            || !id
                .bytes()
                .all(|b| b.is_ascii_alphanumeric() || matches!(b, b'-' | b'_'))
        {
            return Err(format!("{label} requires a nonempty ASCII identifier"));
        }
        if !ids.insert(id) {
            return Err(format!("duplicate GB cheat ID `{id}`"));
        }
        if text("format")? != "game-genie" {
            return Err(format!(
                "GB cheat `{id}` has an unsupported format; expected game-genie"
            ));
        }
        let code = decode(text("code")?).ok_or_else(|| {
            format!("GB cheat `{id}` is not an ABC-DEF or ABC-DEF-GHI Game Genie code")
        })?;
        if let Some(previous) = unique.insert(code, id) {
            return Err(format!(
                "GB cheats `{previous}` and `{id}` duplicate the same code"
            ));
        }
    }
    Ok(unique)
}

pub(super) struct Plan<'a> {
    writes: BTreeMap<usize, (u8, u8, &'a str)>,
    header: [u8; 0x4C],
    image_len: usize,
    pub digest: [u8; 32],
}

pub(super) fn plan<'a>(project: &'a toml::Table, rom: &[u8]) -> Result<Option<Plan<'a>>, String> {
    let codes = codes(project)?;
    if codes.is_empty() {
        return Ok(None);
    }
    let cart = Cartridge::parse(rom).map_err(|e| format!("cannot plan Game Genie codes: {e}"))?;
    let banks = cart.header.layout.rom_banks;
    if banks * ROM_BANK_SIZE != rom.len()
        || !matches!(
            (cart.mapper(), banks),
            (MapperKind::None, 2) | (MapperKind::Mbc5, 2..=512)
        )
    {
        return Err(format!(
            "Game Genie ROM reachability is not supported for this {} board or image geometry",
            cart.mapper().name()
        ));
    }
    let mut writes = BTreeMap::new();
    let mut canonical = Vec::new();
    for (code, id) in codes {
        let upper = code.address >= 0x4000;
        if code.address >= 0x8000 {
            return Err(format!(
                "GB cheat `{id}` has no reachable ROM mapping at ${:04X}",
                code.address
            ));
        }
        let candidate = match (cart.mapper(), upper) {
            (MapperKind::None, true) => 1..2,
            (MapperKind::Mbc5, true) => 0..banks,
            _ => 0..1,
        };
        let mut matched = false;
        for bank in candidate {
            let offset = bank * ROM_BANK_SIZE + usize::from(code.address & 0x3FFF);
            let old = rom[offset];
            if code.guard.is_some_and(|guard| guard != old) {
                continue;
            }
            matched = true;
            if cart.mapper() == MapperKind::Mbc5 && bank == 0 {
                let alias = code.address ^ 0x4000;
                return Err(format!(
                    "GB cheat `{id}` targets a physical ROM byte reachable at both ${:04X} and ${alias:04X}; aliased targets are unsupported",
                    code.address
                ));
            }
            if (0x104..0x150).contains(&offset) {
                return Err(format!(
                    "GB cheat `{id}` targets the cartridge header; header patches are unsupported"
                ));
            }
            if let Some(&(value, _, other)) = writes.get(&offset)
                && value != code.value
            {
                return Err(format!(
                    "GB cheats `{other}` and `{id}` conflict at ROM offset ${offset:X}"
                ));
            }
            writes.insert(offset, (code.value, old, id));
        }
        if !matched {
            return Err(format!(
                "GB cheat `{id}` matches no original byte in any reachable ROM bank at ${:04X}",
                code.address
            ));
        }
        canonical.extend_from_slice(&code.address.to_le_bytes());
        canonical.extend_from_slice(&[
            code.value,
            u8::from(code.guard.is_some()),
            code.guard.unwrap_or(0),
        ]);
    }
    Ok(Some(Plan {
        writes,
        header: rom[0x104..0x150]
            .try_into()
            .map_err(|_| "invalid GB header")?,
        image_len: rom.len(),
        digest: relift_stage::sha256(&canonical),
    }))
}

impl Plan<'_> {
    pub fn apply(&self, rom: &mut [u8]) -> Result<(), String> {
        if rom.len() != self.image_len || rom.get(0x104..0x150) != Some(self.header.as_slice()) {
            return Err("Game Genie cannot be combined with ROM mods that change the header or image geometry".into());
        }
        for (&offset, &(value, old, id)) in &self.writes {
            if rom[offset] != old && rom[offset] != value {
                return Err(format!(
                    "GB cheat `{id}` conflicts with a ROM mod at offset ${offset:X}"
                ));
            }
            rom[offset] = value;
        }
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use relift_gb_formats::synth::{Spec, rom};

    fn project(list: &[(&str, &str)]) -> toml::Table {
        list.iter()
            .map(|(id, code)| {
                format!("[[gb.cheat]]\nid = {id:?}\nformat = \"game-genie\"\ncode = {code:?}\n")
            })
            .collect::<String>()
            .parse()
            .unwrap()
    }

    #[test]
    fn code_fields_follow_pan_docs() {
        assert_eq!(
            decode("3D1-52F-10A"),
            Some(Code {
                address: 0x0152,
                value: 0x3D,
                guard: Some(0x3C)
            })
        );
        assert_eq!(decode("3d1-52f").unwrap().guard, None);
        for bad in ["3D152F", "3D1-52F-1XA", "3D1–52F", "3D1-52F-10AA"] {
            assert!(decode(bad).is_none(), "{bad}");
        }
    }

    #[test]
    fn only_matching_original_banks_are_changed() {
        let mut source = rom(&Spec {
            cart_type: 0x19,
            rom_size: 1,
            ..Spec::default()
        });
        source[0x4200] = 0x3C;
        source[0x8200] = 0x3D;
        source[0xC200] = 0x3C;
        let project = project(&[("one", "5A2-00B-10A")]);
        let plan = plan(&project, &source).unwrap().unwrap();
        let mut patched = source.clone();
        plan.apply(&mut patched).unwrap();
        let markers = [0x0200, 0x4200, 0x8200, 0xC200];
        assert_eq!(
            markers.map(|i| patched[i]),
            [source[0x0200], 0x5A, 0x3D, 0x5A]
        );
        assert_eq!(source[0x4200], 0x3C);
    }

    #[test]
    fn rejects_aliases_empty_guards_out_of_range_and_conflicts() {
        let mut source = rom(&Spec {
            cart_type: 0x19,
            rom_size: 1,
            ..Spec::default()
        });
        source[0x0200] = 0x3C;
        source[0x4200] = 0x3C;
        for (raw, message) in [
            ("5A2-00F", "reachable at both"),
            ("5A2-00B", "reachable at both"),
            ("5A2-00B-00A", "matches no original byte"),
            ("5A2-007", "no reachable ROM mapping"),
        ] {
            let error = plan(&project(&[("control", raw)]), &source).err().unwrap();
            assert!(error.contains(message), "{error}");
        }
        source[0x0200] = 0;
        let error = plan(
            &project(&[("one", "5A2-00B-10A"), ("two", "5B2-00B-10A")]),
            &source,
        )
        .err()
        .unwrap();
        assert!(error.contains("conflict"), "{error}");
    }

    #[test]
    fn codes_use_a_canonical_digest_and_empty_is_disabled() {
        let source = rom(&Spec::default());
        assert!(plan(&project(&[]), &source).unwrap().is_none());
        assert!(
            plan(&"[gb]\ncheat = []".parse().unwrap(), &source)
                .unwrap()
                .is_none()
        );
        let dig =
            |entries: &[(&str, &str)]| plan(&project(entries), &source).unwrap().unwrap().digest;
        let a = [("one", "3D1-52F"), ("two", "1B1-53F")];
        assert_eq!(dig(&a), dig(&[("renamed", "1b1-53f"), ("one", "3d1-52f")]));
        assert_ne!(dig(&a), dig(&a[..1]));
    }
}
