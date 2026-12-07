//! Lifts an RPX and prints what discovery found: `lift FILE.rpx`.
fn main() {
    let path = std::env::args().nth(1).expect("an RPX path");
    let p =
        relift_wiiu::program::Program::load(&std::fs::read(path).expect("reads")).expect("an RPX");
    println!(
        "entry {:#x} sda {:#x} sda2 {:#x} stack {:#x}",
        p.image.entry, p.sda, p.sda2, p.stack
    );
    for (i, at) in p.imports() {
        println!(
            "import {at:#x} {} {}.{}",
            if i.func { "f" } else { "d" },
            i.module,
            i.name
        );
    }
    for s in &p.image.segments {
        println!(
            "segment {} {:#x} {} exec {} write {}",
            s.name,
            s.addr,
            s.data.len(),
            s.exec,
            s.write
        );
    }
    println!("deferred {:?}", p.image.deferred);
    let l = relift_wiiu::program::lift(&p);
    println!(
        "functions {} lifted {} failed {} data {}",
        l.functions,
        l.lifted,
        l.failed.len(),
        l.data_entries
    );
    for f in l.failed.iter().take(20) {
        println!("fail {:#x} {}", f.0, f.1);
    }
}
