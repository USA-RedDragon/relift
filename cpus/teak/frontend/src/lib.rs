//! Ahead-of-time Teak program preparation for guests with a DSP. Program
//! addresses include the page for dispatch, but the sequencer sees a word PC.

use relift_cpu_teak::{decode, lift_interrupt, lift_sequenced, named_stop_words, registers};
use relift_guest::{Frontend, Home, LiftFailure};
use relift_ir::{Block, FpOp, Reg, RegFile, Width};
use std::collections::BTreeMap;
use std::fmt::Write;

const IRQ: u32 = 0x400000;
const PC: u32 = 0x3ffff;

/// One lifted program. The enclosing guest emits the blocks and compiles
/// the dispatch table alongside their shards, not the generic unit table.
pub struct Image {
    /// Function name, sequenced IR, first source word.
    pub blocks: Vec<(String, Block, u64)>,
    /// C translation unit defining the named `rl_teak_image`.
    pub table: String,
    /// Addresses omitted from the table, with their reason.
    pub stops: BTreeMap<u32, String>,
}

/// Teak bindings for a single-instruction dispatch boundary.
pub struct Teak;

fn instruction(address: u32, words: &[u16]) -> Result<Block, &'static str> {
    if address >= IRQ {
        return Err("teak.fetch.page-range");
    }
    let &word = words.first().ok_or("teak.fetch.empty")?;
    let (_, _, len) = decode(word).ok_or("teak.decode.unallocated")?;
    if len > words.len() || (len == 2 && address & PC == PC) {
        return Err("teak.fetch.extension");
    }
    if let Some(reason) = named_stop_words(words) {
        return Err(reason);
    }
    let mut block = lift_sequenced(address & PC, words).map_err(|_| "teak.lift.unsupported")?;
    block.pc = address.into();
    Ok(block)
}

/// Prepare every supplied program word as a possible indirect entry. Gaps
/// and unsupported words do not acquire functions. No instruction is fetched
/// from an adjacent physical page as an extension.
///
/// # Errors
/// Returns an error for an invalid C symbol, an unmapped root or an image
/// with no executable root.
pub fn prepare(symbol: &str, words: &BTreeMap<u32, u16>, roots: &[u32]) -> Result<Image, String> {
    if !symbol.starts_with(|c: char| c.is_ascii_alphabetic())
        || !symbol
            .bytes()
            .all(|c| c.is_ascii_alphanumeric() || c == b'_')
    {
        return Err("teak.image.symbol".into());
    }
    if roots.is_empty() {
        return Err("teak.image.empty-roots".into());
    }
    if let Some(pc) = roots.iter().find(|&pc| !words.contains_key(pc)) {
        return Err(format!("teak.image.unmapped-root at DSP word {pc:#x}"));
    }
    if words.last_key_value().is_some_and(|(&k, _)| k >= IRQ) {
        return Err("teak.fetch.page-range".into());
    }
    let mut table = String::from("#include <relift/teak/dispatch.h>\n");
    let mut entries = String::new();
    let mut rejected = String::new();
    let mut blocks = Vec::new();
    let mut stops = BTreeMap::new();
    for (&address, &word) in words {
        let pair = [word, words.get(&(address + 1)).copied().unwrap_or(0)];
        let len = if words.contains_key(&(address + 1)) {
            2
        } else {
            1
        };
        let block = match instruction(address, &pair[..len]) {
            Ok(b) => b,
            Err(reason) => {
                stops.insert(address, reason.to_owned());
                let length = decode(word).map_or(1, |(_, _, width)| width);
                let guarded = if length == 2 && address & PC != PC && len == 2 {
                    2
                } else {
                    1
                };
                let extension = if guarded == 2 { pair[1] } else { 0 };
                writeln!(
                    rejected,
                    "    {{{address}, {{{word}, {extension}}}, {guarded}, \"{reason}\"}},"
                )
                .unwrap();
                continue;
            }
        };
        let name = format!("{symbol}_pc_{address:x}");
        let ext = if block.len == 2 { pair[1] } else { 0 };
        writeln!(
            entries,
            "    {{{address}, {{{word}, {ext}}}, {}, {name}}},",
            block.len
        )
        .unwrap();
        blocks.push((name, block, u64::from(word)));
    }
    if roots.iter().all(|r| stops.contains_key(r)) {
        let pc = roots[0];
        return Err(format!(
            "teak.image.no-entry: {} at DSP word {pc:#x}",
            stops[&pc]
        ));
    }
    let count = blocks.len();
    blocks.push((format!("{symbol}_irq"), lift_interrupt(IRQ.into()), 0));
    for (name, _, _) in &blocks {
        writeln!(table, "extern uint64_t {name}(rl_teak_cpu *, uint8_t *);").unwrap();
    }
    writeln!(
        table,
        "static const rl_teak_entry {symbol}_entries[] = {{\n{entries}}};"
    )
    .unwrap();
    let stops_init = if stops.is_empty() {
        String::new()
    } else {
        writeln!(
            table,
            "static const rl_teak_rejection {symbol}_rejections[] = {{\n{rejected}}};"
        )
        .unwrap();
        format!(
            ", .rejections = {symbol}_rejections, .rejection_count = {}",
            stops.len()
        )
    };
    writeln!(
        table,
        "const rl_teak_image {symbol} = {{.entries = {symbol}_entries, .count = {count}, .interrupt = {symbol}_irq{stops_init}}};"
    )
    .unwrap();
    Ok(Image {
        blocks,
        table,
        stops,
    })
}

impl Frontend for Teak {
    fn granule(&self) -> u64 {
        1
    }
    fn regs(&self) -> RegFile {
        registers()
    }
    fn stack_pointer(&self) -> Option<Reg> {
        None
    }
    fn preserved(&self) -> Vec<Reg> {
        Vec::new()
    }
    fn lift(&self, bytes: &[u8], pc: u64) -> Result<Block, LiftFailure> {
        let words: Vec<_> = bytes
            .as_chunks::<2>()
            .0
            .iter()
            .take(2)
            .copied()
            .map(u16::from_le_bytes)
            .collect();
        instruction(u32::try_from(pc).unwrap_or(IRQ), &words).map_err(|reason| LiftFailure {
            insn: words.first().copied().unwrap_or(0).into(),
            message: reason.into(),
        })
    }
    fn abi_headers(&self) -> &'static [&'static str] {
        &["relift/teak/abi.h"]
    }
    fn home(&self, r: Reg) -> Home {
        Home::Field(format!("c->regs[{}]", r.index()))
    }
    fn intrinsic(&self, name: &str, args: &[String]) -> Option<String> {
        match name {
            "teak_irq_return" => Some("c->irq_return".into()),
            "teak_irq_vector" => Some("c->irq_vector".into()),
            "teak_check_loop"
            | "teak_read_if"
            | "teak_store_if"
            | "teak_program_read"
            | "teak_program_write"
            | "teak_data_read"
            | "teak_data_write"
            | "teak_check_minus_modulo" => Some(format!("rl_{name}(c, {})", args.join(", "))),
            _ => None,
        }
    }
    fn trap(&self, _: u32) -> String {
        unreachable!("unliftable Teak traps have no image entry")
    }
    fn undefined(&self, _: u64, _: u64) -> String {
        unreachable!("undefined Teak words have no image entry")
    }
    fn monitor(&self) -> &'static str {
        "NULL"
    }
    fn fp(
        &self,
        _: FpOp,
        _: Width,
        _: Width,
        _: &[String],
        _: &dyn Fn(Reg) -> String,
    ) -> Option<String> {
        None
    }
    fn fp_state(&self) -> Vec<Reg> {
        Vec::new()
    }
    fn guard_state(&self, _: u32) -> Option<Reg> {
        None
    }
    fn guard_slow(&self, _: u32, _: u64, _: u64) -> Option<String> {
        None
    }
}
