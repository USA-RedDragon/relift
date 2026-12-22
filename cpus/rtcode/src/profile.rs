use relift_ir::Block;
use relift_rtjit::{Backend, Error, lower};
#[path = "pool.rs"]
mod pool;
use std::io::Write;
use std::path::PathBuf;
use std::sync::{Mutex, OnceLock};
use std::time::Instant;

static PATH: OnceLock<Option<PathBuf>> = OnceLock::new();
static COSTS: Mutex<Vec<String>> = Mutex::new(Vec::new());
pub(crate) fn enabled() -> bool {
    PATH.get_or_init(|| {
        std::env::var_os("RELIFT_JIT_PROFILE")
            .filter(|p| !p.is_empty())
            .map(PathBuf::from)
    })
    .is_some()
}

pub(crate) use pool::accounting::enable;
pub(crate) fn measure<T>(
    be: &Backend,
    speed: &Backend,
    blocks: &[Block],
    place: impl FnOnce(&[u8]) -> Result<T, Error>,
) -> Result<T, Error> {
    let (a, b) = pool::accounting::counts();
    let start = Instant::now();
    let (compiled, lowering) = lower::measure_checked(be, blocks)?;
    let codegen = start.elapsed().saturating_sub(lowering);
    let start = Instant::now();
    let mapping = place(&compiled.code)?;
    let placement = start.elapsed();
    let (allocs, bytes) = pool::accounting::counts();
    let (allocs, bytes) = (allocs.wrapping_sub(a), bytes.wrapping_sub(b));
    let start = Instant::now();
    let comparison = lower::compile_checked(speed, blocks);
    let elapsed = start.elapsed();
    let row = format!(
        "compile {:#x} {} {} {} {} {} {allocs} {bytes} {} {}",
        blocks.first().map_or(0, |b| b.pc),
        blocks.len(),
        compiled.code.len(),
        lowering.as_nanos(),
        codegen.as_nanos(),
        placement.as_nanos(),
        elapsed.as_nanos(),
        comparison.map_or(0, |c| c.code.len())
    );
    COSTS
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner)
        .push(row);
    Ok(mapping)
}

pub(crate) fn dump(engine: &relift_rtcode::Engine) {
    let Some(Some(path)) = PATH.get() else { return };
    let Some(traces) = engine.try_profile() else {
        return;
    };
    let Ok(costs) = COSTS.try_lock() else { return };
    let Ok(file) = relift_cache::StreamWriter::new(path) else {
        return;
    };
    let mut out = std::io::BufWriter::new(file);
    for t in traces {
        let _ = write!(
            out,
            "trace {:#x} {} {} {} {} {} {} ",
            t.pc,
            t.insns,
            t.entries,
            t.ran,
            t.compile_ns.unwrap_or_default(),
            u8::from(t.compiled),
            u8::from(t.replaced)
        );
        for byte in t.bytes {
            let _ = write!(out, "{byte:02x}");
        }
        let _ = writeln!(out);
    }
    for row in costs.iter() {
        let _ = writeln!(out, "{row}");
    }
    if let Ok(file) = out.into_inner() {
        let _ = file.finish();
    }
}
