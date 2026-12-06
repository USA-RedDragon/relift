//! `tabledump FILE.dll...`: discovers each PE image as the Windows guest
//! does and prints its function entries and every jump table, one line
//! each, so two analyzers' outputs can be compared with diff. With
//! `--sysv` first, it discovers with the System V calling convention
//! instead of Windows x64's, to compare the two.

use relift_analyze::discover;
use relift_windows::program::{self, Image};

fn main() {
    let mut args: Vec<String> = std::env::args().skip(1).collect();
    let fe = if args.first().is_some_and(|a| a == "--sysv") {
        args.remove(0);
        relift_cpu_x86::X64
    } else {
        relift_cpu_x86::X64::WIN64
    };
    for path in args {
        let bytes = std::fs::read(&path).expect("read");
        let img = Image::parse(&path, bytes).expect("pe");
        let m = program::module(&img);
        let a = discover(&fe, &m);
        let name = path.rsplit('/').next().unwrap_or(&path);
        for (e, f) in &a.functions {
            println!("{name} fn {e:#x}");
            for (j, t) in &f.tables {
                let ts: Vec<String> = t.iter().map(|x| format!("{x:#x}")).collect();
                println!("{name} table {e:#x} {j:#x} [{}]", ts.join(" "));
            }
        }
    }
}
