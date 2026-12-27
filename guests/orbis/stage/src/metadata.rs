//! File-backed image metadata for runtime diagnostics, independent of the loader ABI.

use std::fmt::Write as _;
use std::ops::Range;

use relift_orbis::Program;
use relift_orbis_formats::elf;
use relift_stage::BoxError;

struct Image<'a> {
    program: &'a Program,
    segment_count: usize,
}

fn mapped_segments(p: &Program) -> impl Iterator<Item = &elf::Segment> {
    p.elf
        .segments
        .iter()
        .filter(|s| matches!(s.kind, elf::PT_LOAD | elf::PT_SCE_RELRO) && s.memsz != 0)
}

fn range(out: &mut String, field: &str, span: Option<Range<u64>>) -> std::fmt::Result {
    let (addr, size) = span.map_or((0, 0), |r| (r.start, r.end - r.start));
    write!(out, ".{field} = {{ {addr:#x}ull, {size:#x}ull }}")
}

pub(super) fn emit(out: &mut String, programs: &[&Program]) -> Result<(), BoxError> {
    let mut images = Vec::with_capacity(programs.len());
    for (i, &program) in programs.iter().enumerate() {
        writeln!(
            out,
            "static const rl_orbis_image_segment orbis_image_{i}_segments[] = {{"
        )?;
        let mut segment_count = 0;
        for segment in mapped_segments(program) {
            let addr = segment
                .vaddr
                .checked_add(program.bias)
                .ok_or("invalid image segment address")?;
            addr.checked_add(segment.memsz)
                .ok_or("invalid image segment length")?;
            let prot =
                ((segment.flags & 4) >> 2) | (segment.flags & 2) | ((segment.flags & 1) << 2);
            writeln!(
                out,
                "    {{ {addr:#x}ull, {:#x}ull, {prot}u }},",
                segment.memsz
            )?;
            segment_count += 1;
        }
        out.push_str("};\n");
        images.push(Image {
            program,
            segment_count,
        });
    }
    out.push_str("static const rl_orbis_image orbis_images[] = {\n");
    for (i, image) in images.iter().enumerate() {
        let (hdr, frame) = image.program.unwind_ranges();
        write!(
            out,
            "    {{ .base = {:#x}ull, .segments = orbis_image_{i}_segments, .segment_count = {}, ",
            image.program.base, image.segment_count
        )?;
        range(out, "eh_frame_hdr", hdr)?;
        out.push_str(", ");
        range(out, "eh_frame", frame)?;
        out.push_str(" },\n");
    }
    out.push_str("};\n");
    Ok(())
}
