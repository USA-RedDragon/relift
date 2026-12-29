use super::tiny;

#[test]
fn static_copied_ram_opcode_variants_execute_and_unknown_variant_stops() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("e2e-sms-ram-variants");
    for (arm, tail) in [
        ("known", &[0x3E, 0x5A, 0x32, 0x03, 0xC0, 0x18, 0xFE][..]),
        (
            "unknown",
            &[
                0xDB, 0xDC, 0xF6, 0x80, 0x32, 0x00, 0xC8, 0xCD, 0x00, 0xC8, 0x18, 0xFE,
            ],
        ),
    ] {
        let code = [
            &[
                0xF3, 0x31, 0xF0, 0xDF, 0x21, 0x00, 0x10, 0x11, 0x00, 0xC8, 0x01, 2, 0, 0xED, 0xB0,
            ][..],
            &[0x3E, 0x0F, 0xCD, 0, 0xC8, 0x32, 0, 0xC0],
            &[
                0x3E, 0x3C, 0x32, 0, 0xC8, 0x3E, 0x0F, 0xCD, 0, 0xC8, 0x32, 1, 0xC0,
            ],
            &[
                0x3E, 0x3D, 0x32, 0, 0xC8, 0x3E, 0x0F, 0xCD, 0, 0xC8, 0x32, 2, 0xC0,
            ],
            tail,
        ]
        .concat();
        let mut cart = vec![0; 0x8000];
        cart[..code.len()].copy_from_slice(&code);
        cart[0x1000..0x1002].copy_from_slice(&[0x2F, 0xC9]);
        cart[0x7FF0..0x7FF8].copy_from_slice(b"TMR SEGA");
        cart[0x7FFF] = 0x4C;
        let project = root.join(arm);
        std::fs::create_dir_all(&project).unwrap();
        let image = project.join(format!("{arm}.sms"));
        relift_cache::write_if_changed(&image, &cart).unwrap();
        let cache = project.join("cache");
        let cache_str = cache.to_str().unwrap();
        let imported = tiny::relift(
            &project,
            &["--cache-dir", cache_str, "import", image.to_str().unwrap()],
        );
        assert!(
            imported.status.success(),
            "{}",
            String::from_utf8_lossy(&imported.stderr)
        );
        let built = tiny::relift_env(
            &project,
            &["--cache-dir", cache_str, "-j", "4", "build"],
            &[("RELIFT_SMS_TRACE", ""), ("RELIFT_TEST_SEED", "off")],
        );
        assert!(
            built.status.success(),
            "{}",
            String::from_utf8_lossy(&built.stderr)
        );
        let ram = project.join("ram.bin");
        let runtime = cache.join(format!("projects/{arm}/build/host/{arm}"));
        let output = tiny::deadline::child_output(
            relift_proc::command(runtime)
                .args([
                    "--headless",
                    "--frames",
                    "2",
                    "--no-audio",
                    "--no-save",
                    "--dump-ram",
                    ram.to_str().unwrap(),
                ])
                .env("RELIFT_REPORT_DIR", &project),
            std::time::Duration::from_secs(30),
        )
        .expect("the lifted fixture runs");
        let stderr = String::from_utf8_lossy(&output.stderr);
        if arm == "known" {
            assert!(output.status.success(), "{stderr}");
            assert_eq!(
                &std::fs::read(ram).expect("lifted RAM dump")[..4],
                &[0xF0, 0x10, 0x0E, 0x5A]
            );
        } else {
            assert_eq!(output.status.code(), Some(70), "{stderr}");
            assert!(
                stderr.contains("no lifted code at guest 0xc800"),
                "{stderr}"
            );
        }
    }
    std::fs::remove_dir_all(root).unwrap();
}
