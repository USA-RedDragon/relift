//! Synthetic Pokémon Mini cartridge: native CLI import, build and run without a BIOS.

mod tiny;

use std::{fs, process::Output};

const TITLE: &str = "SYNTH LCD";

fn cartridge(pixel: u8) -> Vec<u8> {
    let mut rom = vec![0xFF; 0x10000];
    rom[0x2100..0x2102].copy_from_slice(b"MN");
    rom[0x2102..0x2108].copy_from_slice(&[0xCE, 0xC4, 0, 0xF3, 0xF9, 0]);
    rom[0x21A4..0x21AC].copy_from_slice(b"NINTENDO");
    rom[0x21AC..0x21B0].copy_from_slice(b"SYNT");
    rom[0x21B0..0x21BC].fill(b' ');
    rom[0x21B0..0x21B0 + TITLE.len()].copy_from_slice(TITLE.as_bytes());
    rom[0x2200..0x2211].copy_from_slice(&[
        0xB4, 0x20, 0xDD, 0xFE, 0x2F, 0xDD, 0xFE, 0xAF, 0xDD, 0xFE, 0x00, 0xDD, 0xFF, pixel, 0xF1,
        0xFF, 0xFF,
    ]);
    rom
}

fn success(out: &Output) -> String {
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{}: {stderr}", out.status);
    String::from_utf8(out.stdout.clone()).expect("text output")
}

fn picture_hash(first: u8) -> u64 {
    std::iter::once(first)
        .chain(std::iter::repeat_n(234, 96 * 64 - 1))
        .fold(14695981039346656037, |h, value| {
            (h ^ u64::from(value)).wrapping_mul(1099511628211)
        })
}

#[test]
fn the_cli_runs_a_lifted_lcd_write() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    for (name, pixel, expected) in [("blank", 0, 234), ("dot", 1, 0)] {
        let root = tiny::scratch(&format!("e2e-pokemini-{name}"));
        let project = root.join("sample");
        fs::create_dir_all(&project).unwrap();
        let image = root.join("cart.min");
        relift_cache::write_if_changed(&image, &cartridge(pixel)).unwrap();
        let cache = root.join("cache");
        let cache_arg = cache.to_str().unwrap();
        success(&tiny::relift(
            &project,
            &["--cache-dir", cache_arg, "import", image.to_str().unwrap()],
        ));
        let manifest: toml::Table =
            toml::from_str(&fs::read_to_string(project.join("relift.toml")).unwrap()).unwrap();
        assert_eq!(manifest["game"]["guest"].as_str(), Some("pokemini"));
        assert_eq!(manifest["game"]["title"].as_str(), Some(TITLE));
        success(&tiny::relift(
            &project,
            &["--cache-dir", cache_arg, "build"],
        ));
        let host = cache.join("projects/sample/build/host");
        assert_eq!(fs::read(host.join("unresolved.txt")).unwrap(), b"");
        assert_eq!(fs::read(host.join("unlifted.txt")).unwrap(), b"");
        let out = tiny::relift_env(
            &project,
            &[
                "--cache-dir",
                cache_arg,
                "run",
                "--",
                "--headless",
                "--frames",
                "4",
            ],
            &[("RELIFT_REPORT_DIR", root.to_str().unwrap())],
        );
        let stdout = success(&out);
        assert!(
            stdout
                .lines()
                .any(|line| line == format!("frames 4 hash {:016x}", picture_hash(expected))),
            "{stdout}"
        );
        fs::remove_dir_all(root).unwrap();
    }
}

fn run_program(name: &str, program: &[u8]) -> Output {
    let root = tiny::scratch(&format!("e2e-pokemini-{name}"));
    let project = root.join("sample");
    fs::create_dir_all(&project).unwrap();
    let image = root.join("cart.min");
    let mut rom = cartridge(0);
    rom[0x2200..0x2211].fill(0xFF);
    rom[0x2200..0x2200 + program.len()].copy_from_slice(program);
    relift_cache::write_if_changed(&image, &rom).unwrap();
    let cache = root.join("cache");
    let cache_arg = cache.to_str().unwrap();
    success(&tiny::relift(
        &project,
        &["--cache-dir", cache_arg, "import", image.to_str().unwrap()],
    ));
    success(&tiny::relift(
        &project,
        &["--cache-dir", cache_arg, "build"],
    ));
    let out = tiny::relift_env(
        &project,
        &[
            "--cache-dir",
            cache_arg,
            "run",
            "--",
            "--headless",
            "--frames",
            "4",
        ],
        &[("RELIFT_REPORT_DIR", root.to_str().unwrap())],
    );
    fs::remove_dir_all(root).unwrap();
    out
}

fn stopped(out: &Output, message: &str) {
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(!out.status.success(), "expected a nonzero exit: {stderr}");
    assert!(stderr.contains(message), "expected {message:?}: {stderr}");
}

#[test]
fn the_cli_names_an_accepted_timer_interrupt() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let mut program = [
        0xB4, 0x20, 0xDD, 0x21, 0x40, 0xDD, 0x24, 0x20, 0xDD, 0x40, 0, 0x9F, 0, 0xF1, 0xFF,
    ];
    success(&run_program("irq-enable-only", &program));
    program[10] = 1;
    stopped(
        &run_program("timer-irq", &program),
        "interrupt source 0x0b: interrupt dispatch is not implemented",
    );
}

#[test]
fn the_cli_names_unsupported_bios_services() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    stopped(
        &run_program("bios-vector", &[0xFC, 0x48, 0xF1, 0xFF]),
        "BIOS service vector 0x24 is not implemented",
    );
    stopped(
        &run_program("bios-address", &[0xF2, 0xFE, 0xE1, 0xF1, 0xFF]),
        "BIOS service at 0x0400 is not implemented",
    );
}
