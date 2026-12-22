//! `cargo run --release --no-default-features --features x86 --example compile_bench -- PROFILE [rounds]`

#[cfg(all(feature = "x86", target_arch = "x86_64", any(unix, windows), not(test)))]
#[path = "../src/pool.rs"]
mod pool;

#[cfg(all(feature = "x86", target_arch = "x86_64", any(unix, windows), not(test)))]
fn main() {
    use relift_guest::Frontend;
    use relift_ir::{Flow, Next};
    use relift_rtjit::{Backend, lower};
    use std::time::Instant;
    let mut args = std::env::args().skip(1);
    let text = std::fs::read_to_string(args.next().expect("profile path")).expect("read profile");
    let rounds = args
        .next()
        .map_or(1, |s| s.parse::<usize>().expect("rounds"))
        .max(1);
    let mut traces = Vec::new();
    let mut skipped = 0;
    let mut prep = std::time::Duration::ZERO;
    let fe = relift_cpu_x86::X64::WIN64;
    for line in text.lines() {
        let fields: Vec<_> = line.split_whitespace().collect();
        let ["trace", addr, count, _, _, _, "1", _, hex] = fields.as_slice() else {
            continue;
        };
        let mut pc = u64::from_str_radix(addr.trim_start_matches("0x"), 16).expect("pc");
        let n = count.parse::<usize>().expect("instruction count");
        let bytes: Vec<_> = hex
            .as_bytes()
            .chunks(2)
            .map(|pair| {
                u8::from_str_radix(std::str::from_utf8(pair).unwrap(), 16).expect("code byte")
            })
            .collect();
        let mut rest = &bytes[..];
        let mut blocks = Vec::new();
        while blocks.len() < n && !rest.is_empty() {
            let Ok(b) = fe.lift(rest, pc) else { break };
            let Some(next) = rest.get(b.len.max(1) as usize..) else {
                break;
            };
            rest = next;
            pc = match (b.exit.flow, b.exit.next) {
                (Flow::Jump | Flow::Call { .. }, Next::Const(t)) => t,
                (Flow::Jump, Next::Select { not_taken, .. }) => not_taken,
                _ => pc.wrapping_add(u64::from(b.len)),
            };
            blocks.push(b);
        }
        if blocks.is_empty()
            || blocks.len() != n
            || !rest.is_empty()
            || lower::check(&blocks).is_err()
        {
            skipped += 1;
            continue;
        }
        let start = Instant::now();
        traces.push(lower::prepare(&blocks));
        prep += start.elapsed();
    }
    assert!(!traces.is_empty(), "no compiled traces in profile");
    let n = traces.len() as f64;
    let insns = traces.iter().map(Vec::len).sum::<usize>();
    let speed = Backend::host_with(false).unwrap();
    let none = speed.unoptimized().unwrap();
    let ir: usize = traces
        .iter()
        .map(|blocks| lower::lower(&none, blocks).unwrap().dfg.num_insts())
        .sum();
    println!(
        "{} traces, {skipped} skipped, {:.2} us prep/trace, {:.2} IR ops/instruction",
        traces.len(),
        prep.as_secs_f64() * 1e6 / n,
        ir as f64 / insns as f64
    );
    pool::accounting::enable();
    for (name, be) in [
        ("none", none),
        ("quick", Backend::quick(false).unwrap()),
        ("speed", speed),
        ("speed+verify", Backend::host_with(true).unwrap()),
    ] {
        for reuse in [true, false] {
            let _ = cranelift_codegen::timing::take_current();
            let mut best = f64::INFINITY;
            let mut stats = (0, 0, 0);
            for _ in 0..rounds {
                let (a, b) = pool::accounting::counts();
                let now = Instant::now();
                let mut code = 0;
                for blocks in &traces {
                    code += if reuse {
                        lower::compile(&be, blocks).unwrap().code.len()
                    } else {
                        be.compile_with_locs(lower::lower(&be, blocks).unwrap())
                            .unwrap()
                            .0
                            .len()
                    };
                }
                let elapsed = now.elapsed().as_secs_f64();
                let (x, y) = pool::accounting::counts();
                if elapsed < best {
                    best = elapsed;
                    stats = (x - a, y - b, code);
                }
            }
            println!(
                "{name} reuse={reuse} {:.2} us/trace {:.1} allocs/trace {:.1} KiB/trace {:.0} code bytes/trace",
                best * 1e6 / n,
                stats.0 as f64 / n,
                stats.1 as f64 / n / 1024.,
                stats.2 as f64 / n
            );
            println!("{}", cranelift_codegen::timing::take_current());
        }
    }
}

#[cfg(not(all(feature = "x86", target_arch = "x86_64", any(unix, windows), not(test))))]
fn main() {
    eprintln!("compile_bench requires --no-default-features --features x86 on an x86-64 desktop");
}
