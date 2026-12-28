use super::{Spec, check_whole, kernel, rip, synth};

fn run(name: &str, code: Vec<u8>, stop: Option<&str>) {
    let bytes = synth::build_split(
        &Spec {
            code,
            imports: vec![kernel(&["scePthreadCreate", "_exit"])],
            ps5_tags: true,
            ..Spec::default()
        },
        &[0; 16],
    );
    check_whole(name, &bytes, stop);
}

#[test]
fn whole_clock() {
    let mut code = vec![0x31, 0xc0, 0x0f, 0xa2, 0x85, 0xc0, 0x75, 2, 15, 11];
    let stamp = [
        0x0f, 0xae, 0xe8, 15, 0x31, 0x48, 0xc1, 0xe2, 32, 0x48, 9, 0xd0,
    ];
    code.extend(stamp);
    code.extend([0x49, 0x89, 0xc4, 0xb9, 0, 4, 0, 0, 0xf3, 0x90, 0xe2, 0xfc]);
    code.extend(stamp);
    code.extend([0x4c, 0x39, 0xe0, 0x77, 2, 15, 11, 0xbf, 37, 0, 0, 0]);
    rip(&mut code, &[0xff, 0x15], 0x4018);
    run("whole-clock", code, None);
}

#[test]
fn whole_stack_guard() {
    let code = vec![
        0xb9, 1, 8, 0, 0, 0x48, 0x81, 0xec, 0, 16, 0, 0, 0xc6, 4, 0x24, 1, 0xe2, 0xf3, 15, 11,
    ];
    run("whole-guard", code, Some("guest signal 11"));
}

#[test]
fn whole_exit_with_spinning_worker() {
    let mut code = Vec::new();
    rip(&mut code, &[0x48, 0x8d, 0x3d], 0x4000);
    code.extend([0x31, 0xf6, 0x31, 0xc9, 0x45, 0x31, 0xc0]);
    rip(&mut code, &[0x48, 0x8d, 0x15], 96);
    rip(&mut code, &[0xff, 0x15], 0x4010);
    code.extend([0x85, 0xc0, 0x74, 2, 15, 11, 0xf3, 0x90]);
    rip(&mut code, &[0x83, 0x3d], 0x4008 - 1);
    code.extend([1, 0x75, 0xf5, 0xbf, 37, 0, 0, 0]);
    rip(&mut code, &[0xff, 0x15], 0x4018);
    code.resize(96, 0xcc);
    rip(&mut code, &[0xff, 5], 0x4008);
    code.extend([0xf3, 0x90, 0xeb, 0xfc]);
    run("whole-spin", code, None);
}
