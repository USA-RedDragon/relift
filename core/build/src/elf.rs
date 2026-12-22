use object::elf::{self, Rel64, Rela64, SectionHeader64};
use object::endian::{LittleEndian, U32};
use object::pod::{Pod, slice_from_all_bytes_mut};
use object::read::elf::{ElfFile64, SectionHeader, Sym};
use std::collections::BTreeSet;
use std::io::{self, Write};
use std::path::Path;

const LE: LittleEndian = LittleEndian;

fn invalid(err: impl std::fmt::Display) -> io::Error {
    io::Error::new(io::ErrorKind::InvalidData, format!("library object: {err}"))
}

fn entries<'a, T: Pod>(
    data: &'a mut [u8],
    section: &SectionHeader64<LittleEndian>,
) -> io::Result<&'a mut [T]> {
    let (offset, size) = section
        .file_range(LE)
        .ok_or_else(|| invalid("missing section data"))?;
    let start = usize::try_from(offset).map_err(invalid)?;
    let end = usize::try_from(
        offset
            .checked_add(size)
            .ok_or_else(|| invalid("section size overflow"))?,
    )
    .map_err(invalid)?;
    let bytes = data
        .get_mut(start..end)
        .ok_or_else(|| invalid("section outside object"))?;
    slice_from_all_bytes_mut(bytes).map_err(|()| invalid("invalid section entries"))
}

pub(super) fn archive(path: &Path, data: &[u8], exports: &[u8]) -> io::Result<()> {
    let exports: BTreeSet<&[u8]> = exports
        .split(|&b| b == b'\n')
        .filter(|s| !s.is_empty())
        .collect();
    let elf = ElfFile64::<LittleEndian>::parse(data).map_err(invalid)?;
    let header = elf.elf_header();
    if header.e_type.get(LE) != elf::ET_REL
        || !matches!(header.e_machine.get(LE), elf::EM_AARCH64 | elf::EM_X86_64)
    {
        return Err(invalid("expected x86-64 or AArch64 ELF relocatable"));
    }
    let sections = elf.elf_section_table();
    let symbols = elf.elf_symbol_table();
    let symtab = symbols.section();
    let mut locals = Vec::new();
    let mut globals = Vec::new();
    let mut archive_names = Vec::new();
    for (i, sym) in symbols.symbols().iter().copied().enumerate() {
        let mut sym = sym;
        if sym.is_local() {
            locals.push((i, sym));
            continue;
        }
        if !sym.is_undefined(LE) {
            let name = sym.name(LE, symbols.strings()).map_err(invalid)?;
            if !exports.contains(name) {
                sym.set_st_info(elf::STB_LOCAL, sym.st_type());
                locals.push((i, sym));
                continue;
            }
            archive_names.push(name);
        }
        globals.push((i, sym));
    }
    let first_global = u32::try_from(locals.len()).map_err(invalid)?;
    let mut order = vec![0; symbols.len()];
    let mut output = data.to_vec();
    let table = entries(&mut output, sections.section(symtab).map_err(invalid)?)?;
    for (new, ((old, symbol), slot)) in locals.into_iter().chain(globals).zip(table).enumerate() {
        *slot = symbol;
        order[old] = u32::try_from(new).map_err(invalid)?;
    }
    let renumber = |old: u32| {
        order
            .get(old as usize)
            .copied()
            .ok_or_else(|| invalid("invalid symbol index"))
    };
    let shoff = usize::try_from(header.e_shoff.get(LE)).map_err(invalid)?;
    let header_size = size_of::<SectionHeader64<LittleEndian>>();
    for (index, section) in sections.enumerate() {
        let info = if index == symtab {
            first_global
        } else if section.sh_link.get(LE) as usize == symtab.0 {
            match section.sh_type.get(LE) {
                elf::SHT_REL => {
                    for rel in entries::<Rel64<LittleEndian>>(&mut output, section)? {
                        rel.set_r_info(LE, renumber(rel.r_sym(LE))?, rel.r_type(LE));
                    }
                    continue;
                }
                elf::SHT_RELA => {
                    for rel in entries::<Rela64<LittleEndian>>(&mut output, section)? {
                        rel.set_r_info(
                            LE,
                            false,
                            renumber(rel.r_sym(LE, false))?,
                            rel.r_type(LE, false),
                        );
                    }
                    continue;
                }
                elf::SHT_SYMTAB_SHNDX => {
                    let table = entries::<U32<LittleEndian>>(&mut output, section)?;
                    if table.len() != order.len() {
                        return Err(invalid("invalid extended symbol index table"));
                    }
                    let original = table.to_vec();
                    for (old, &new) in order.iter().enumerate() {
                        table[new as usize] = original[old];
                    }
                    continue;
                }
                elf::SHT_GROUP => renumber(section.sh_info.get(LE))?,
                kind => {
                    return Err(invalid(format!(
                        "unsupported section linked to symbol table: {kind:?}"
                    )));
                }
            }
        } else {
            continue;
        };
        let header_offset = shoff + index.0 * header_size;
        let (section, _) = object::pod::from_bytes_mut::<SectionHeader64<LittleEndian>>(
            &mut output[header_offset..],
        )
        .map_err(|()| invalid("invalid section header"))?;
        section.sh_info.set(LE, info);
    }
    write_archive(path, &output, &archive_names)
}

fn write_archive(path: &Path, member: &[u8], names: &[&[u8]]) -> io::Result<()> {
    const MAGIC: &[u8] = b"!<arch>\n";
    const HEADER: usize = 60;
    let count = u32::try_from(names.len()).map_err(invalid)?;
    let mut index_bytes = size_of::<u32>() * (1 + names.len());
    index_bytes += names.iter().map(|name| name.len() + 1).sum::<usize>();
    let padded_index = index_bytes.next_multiple_of(2);
    let offset = u32::try_from(MAGIC.len() + HEADER + padded_index).map_err(invalid)?;
    let mut file = io::BufWriter::new(relift_cache::StreamWriter::new(path)?);
    let header = |name, size| {
        format!(
            "{name:<16}{:<12}{:<6}{:<6}{:<8}{size:<10}`\n",
            0, 0, 0, "644"
        )
    };
    file.write_all(MAGIC)?;
    file.write_all(header("/", padded_index).as_bytes())?;
    file.write_all(&count.to_be_bytes())?;
    for _ in names {
        file.write_all(&offset.to_be_bytes())?;
    }
    for name in names {
        file.write_all(name)?;
        file.write_all(&[0])?;
    }
    if padded_index != index_bytes {
        file.write_all(&[0])?;
    }
    file.write_all(header("product.o/", member.len()).as_bytes())?;
    file.write_all(member)?;
    if !member.len().is_multiple_of(2) {
        file.write_all(b"\n")?;
    }
    file.into_inner().map_err(|e| e.into_error())?.finish()?;
    Ok(())
}
