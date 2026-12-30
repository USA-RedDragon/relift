use std::collections::BTreeSet;
use std::ffi::{OsStr, OsString};
use std::fmt::Write as _;

use relift_orbis::Program;
use relift_orbis_formats::elf::PT_TLS;
use relift_stage::BoxError;

use super::{c_string, optional, tls::Tls};

const WEB_API: &str = "libSceNpCppWebApi";
const MISSING_PATH: usize = usize::MAX - 1;

fn dependencies(p: &Program, companions: &[&Program], unavailable: &[OsString]) -> BTreeSet<usize> {
    let Some(parent) = &p.elf.dynamic else {
        return BTreeSet::new();
    };
    let staged = companions
        .iter()
        .enumerate()
        .filter_map(|(i, child)| child.elf.dynamic.as_ref().map(|child| (i, child)));
    let mut deps = BTreeSet::new();
    for required in &parent.needed_modules {
        let same_name = staged.clone().filter_map(|(i, d)| {
            let m = d.module.as_ref()?;
            (m.name == required.name).then_some((i, m))
        });
        let mut exact = same_name.clone().filter_map(|(i, m)| {
            (m.major == required.major && m.minor == required.minor).then_some(i)
        });
        if let Some(i) = exact.next() {
            deps.insert(if exact.next().is_some() {
                usize::MAX
            } else {
                i
            });
        } else if same_name.count() != 0 {
            deps.insert(usize::MAX);
        }
    }
    for name in &parent.needed {
        let path = name.strip_prefix("/app0/sce_module/");
        let mut exact = staged
            .clone()
            .filter_map(|(i, d)| (d.soname.as_ref() == Some(name)).then_some(i))
            .chain(unavailable.iter().enumerate().filter_map(|(i, file)| {
                (file == OsStr::new(path.unwrap_or(name))).then_some(companions.len() + i)
            }));
        if let Some(i) = exact.next() {
            deps.insert(if exact.next().is_some() {
                usize::MAX
            } else {
                i
            });
        } else if path.is_some() {
            deps.insert(MISSING_PATH);
        }
    }
    deps
}

fn address(p: &Program, value: Option<u64>) -> Result<u64, BoxError> {
    value.map_or(Ok(0), |value| {
        value
            .checked_add(p.bias)
            .ok_or_else(|| "invalid Orbis companion address".into())
    })
}

fn range(p: &Program, value: Option<(u64, u64)>) -> Result<(u64, u64), BoxError> {
    let Some((addr, size)) = value else {
        return Ok((0, 0));
    };
    Ok((address(p, Some(addr))?, size))
}

pub(super) fn emit(
    c: &mut String,
    programs: &[&Program],
    unavailable: &[OsString],
    tls: &Tls,
) -> Result<usize, BoxError> {
    let (main, companions) = programs.split_first().ok_or("no Orbis main image")?;
    let count = companions
        .len()
        .checked_add(unavailable.len())
        .ok_or("invalid Orbis companion count")?;
    let deps: Vec<_> = companions
        .iter()
        .map(|p| dependencies(p, companions, unavailable))
        .collect();
    let mut startup = vec![false; companions.len()];
    let mut visit: Vec<_> = dependencies(main, companions, unavailable)
        .into_iter()
        .collect();
    while let Some(i) = visit.pop() {
        if i == usize::MAX {
            return Err("ambiguous or incompatible required PS5 companion".into());
        }
        if i == MISSING_PATH {
            return Err("unresolved required PS5 sce_module path".into());
        }
        let Some(seen) = startup.get_mut(i) else {
            let ordinal = i - companions.len() + 1;
            return Err(format!("required PS5 companion {ordinal} is encrypted").into());
        };
        if !std::mem::replace(seen, true) {
            visit.extend(deps[i].iter().copied());
        }
    }
    if count == 0 {
        return Ok(0);
    }
    for (i, edges) in deps
        .iter()
        .enumerate()
        .filter(|(_, edges)| !edges.is_empty())
    {
        write!(c, "static const size_t companion_deps_{i}[] = {{ ")?;
        for d in edges {
            if *d >= count {
                c.push_str("SIZE_MAX, ");
            } else {
                write!(c, "{d}, ")?;
            }
        }
        c.push_str("};\n");
    }
    c.push_str("static const rl_orbis_companion orbis_companions[] = {\n");
    for (i, p) in companions.iter().enumerate() {
        let d = p.elf.dynamic.as_ref();
        let module = d.and_then(|d| d.module.as_ref()).map(|m| m.name.as_str());
        let name = module.or_else(|| d.and_then(|d| d.soname.as_deref()));
        let id = if module == Some(WEB_API) { 0x115 } else { 0 };
        let (pre, presz) = range(p, d.and_then(|d| d.preinit_array))?;
        let (init, initsz) = range(p, d.and_then(|d| d.init_array))?;
        let (fini, finisz) = range(p, d.and_then(|d| d.fini_array))?;
        let module_id = tls.module_id(i + 1);
        writeln!(
            c,
            "    {{ .name = {}, .image_base = {:#x}ull, .sysmodule_id = {id:#x}u, .startup = {}, .needs_tls = {}, .tls_module_id = {module_id},",
            optional(name),
            p.base,
            startup[i],
            p.elf.segment(PT_TLS).is_some_and(|s| s.memsz != 0)
        )?;
        writeln!(
            c,
            "      .entry = {:#x}ull, .init = {:#x}ull, .fini = {:#x}ull,",
            address(p, (p.elf.entry != 0).then_some(p.elf.entry))?,
            address(p, d.and_then(|d| d.init))?,
            address(p, d.and_then(|d| d.fini))?
        )?;
        writeln!(
            c,
            "      .preinit = {{{pre:#x}ull, {presz}ull}}, .init_array = {{{init:#x}ull, {initsz}ull}}, .fini_array = {{{fini:#x}ull, {finisz}ull}},"
        )?;
        if !deps[i].is_empty() {
            writeln!(
                c,
                "      .dependencies = companion_deps_{i}, .dependency_count = {},",
                deps[i].len()
            )?;
        }
        c.push_str("    },\n");
    }
    for i in 0..unavailable.len() {
        writeln!(
            c,
            "    {{ .name = {}, .unavailable = \"encrypted\" }},",
            c_string(&format!("unavailable bundled module {}", i + 1))
        )?;
    }
    c.push_str("};\n");
    Ok(count)
}
