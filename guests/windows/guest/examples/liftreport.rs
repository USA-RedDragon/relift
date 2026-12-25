//! `liftreport FILE.exe...`: lifts each PE image as `relift build` does,
//! with the frontend of its machine (x86-64 or ARM64), discards the C, and
//! prints one line per image (functions, instructions, unlifted count)
//! followed by every unlifted instruction with its reason. Exits 1 when any
//! instruction did not lift.

use relift_windows::lift::lift_module;
use relift_windows::program::Image;

fn main() {
    let mut failed = false;
    for (index, path) in std::env::args().skip(1).enumerate() {
        let bytes = std::fs::read(&path).expect("read");
        let name = path.rsplit('/').next().unwrap_or(&path).to_string();
        let img = Image::parse(&name, bytes).expect("pe");
        let lifted = lift_module(&img, index, [0; 32], &|_, _| {});
        println!(
            "{name} {:?} functions {} instructions {} unlifted {}",
            img.isa(),
            lifted.functions,
            lifted.instructions,
            lifted.unlifted.len()
        );
        for u in &lifted.unlifted {
            failed = true;
            println!(
                "  {:#x} {:#010x} {}",
                u.at,
                u.failure.insn,
                u.failure.message.chars().take(160).collect::<String>()
            );
        }
    }
    std::process::exit(i32::from(failed));
}
