//! A PE library and its explicitly selected DLL peers form one process.
use super::{BTreeMap, BoxError, Project, fs};
use relift_guest::ModulePlan;
use relift_windows::{
    library::{BASE, plan_at},
    program::Image,
};
use std::fmt::Write;

pub(super) fn place(
    project: &Project,
    bytes: Vec<u8>,
    mut gates: BTreeMap<String, u64>,
) -> Result<(Vec<Image>, ModulePlan), BoxError> {
    let mut seen = std::collections::BTreeSet::new();
    let mut images = Vec::<Image>::new();
    let mut vk = std::collections::BTreeSet::new();
    for (i, path) in std::iter::once(&project.root)
        .chain(&project.peers)
        .enumerate()
    {
        let file = path
            .file_name()
            .and_then(|s| s.to_str())
            .ok_or("invalid PE path")?;
        let name = file.to_ascii_lowercase();
        if !seen.insert(name.clone())
            || !file
                .bytes()
                .all(|c| c.is_ascii_graphic() && !matches!(c, b'"' | b'\\'))
        {
            return Err("duplicate or invalid PE file name".into());
        }
        let mut img = Image::parse(
            file,
            if i == 0 {
                bytes.clone()
            } else {
                fs::read(path)?
            },
        )?;
        let size = u64::from(img.pe.size_of_image);
        let mut base = if project.peers.is_empty() {
            BASE
        } else {
            img.pe.image_base
        };
        loop {
            if !(BASE..(1 << 47)).contains(&base)
                || !base.is_multiple_of(BASE)
                || base + size >= 1 << 47
            {
                return Err("invalid PE process address".into());
            }
            let Some(other) = images.iter().find(|m| {
                base < m.base() + u64::from(m.pe.size_of_image) && m.base() < base + size
            }) else {
                break;
            };
            base = (other.base() + u64::from(other.pe.size_of_image)).next_multiple_of(BASE);
        }
        if !project.peers.is_empty() {
            for e in img.pe.exports().1 {
                let pc = base + u64::from(e.rva);
                if let Some(symbol) = e.name
                    && e.forward.is_none()
                    && img.is_code(img.base() + u64::from(e.rva))
                {
                    gates.insert(format!("{name}!{symbol}"), pc);
                }
            }
        }
        for import in img
            .pe
            .imports()
            .into_iter()
            .chain(img.pe.delay_imports())
            .filter(|m| m.dll.eq_ignore_ascii_case("vulkan-1.dll"))
        {
            for e in import.entries {
                if let relift_objfile::pe::ImportName::Name(_, name) = e.name
                    && !gates.contains_key(&format!("vulkan-1.dll!{name}"))
                {
                    vk.insert(format!("vulkan!{name}"));
                }
            }
        }
        img.rebase(base)?;
        images.push(img);
    }
    let low = gates
        .values()
        .filter(|&&a| a < BASE)
        .max()
        .map_or(0x1000, |a| a + 4);
    for (i, key) in vk.iter().enumerate() {
        gates.insert(key.clone(), low + 4 * i as u64);
    }
    let mut plans = Vec::new();
    let mut placed = Vec::new();
    for img in images {
        let base = img.base();
        let (img, p) = plan_at(img, base, &gates)?;
        placed.push(img);
        plans.push(p);
    }
    let mut root = plans.remove(0);
    for mut peer in plans {
        if peer.tp_relative.len() > 2 {
            return Err("multi-DLL static TLS requires separate slots".into());
        }
        root.mappings.append(&mut peer.mappings);
        root.provided.append(&mut peer.provided);
    }
    root.provided.sort();
    root.provided.dedup();
    root.mappings.sort_by_key(|m| m.range.start);
    Ok((placed, root))
}

pub(super) fn index(images: &[Image]) -> Result<(String, Vec<serde_json::Value>, u64), BoxError> {
    let mut c = String::from(
        "#include <stdint.h>\n#define RL_EMBED_CODE 1\nstatic inline uint64_t embed_code_index(uint64_t pc) {\nif (pc < 65536) return pc;\n",
    );
    let mut slots = BASE;
    let mut layout = Vec::new();
    for img in images {
        let base = img.base();
        let size = u64::from(img.pe.size_of_image);
        writeln!(
            c,
            "if (pc - {base}ull < {size}ull) return {slots}ull + (pc - {base}ull);"
        )?;
        layout.push(serde_json::json!({"name":img.name,"base":base,"size":size}));
        slots += size;
    }
    writeln!(
        c,
        "return UINT64_MAX;\n}}\n#define EMBED_CODE_SLOTS {slots}ull"
    )?;
    Ok((c, layout, slots))
}
