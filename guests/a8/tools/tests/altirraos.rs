//! `relift-a8img check-os` and `build-os` over the vendored AltirraOS
//! sources: the notice check, the loud failure without MADS, and (only when
//! MADS is given, as an ignored test otherwise) the exact image sizes and
//! the sha256 of each image MADS 2.1.9 makes.

use std::path::{Path, PathBuf};
use std::process::{Output, Stdio};

use relift_a8_tools::altirraos::{self, IMAGES, MADS_ENV, MADS_MISSING};

fn dir(name: &str) -> PathBuf {
    let d = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join(name);
    let _ = std::fs::remove_dir_all(&d);
    std::fs::create_dir_all(&d).expect("the scratch dir is creatable");
    d
}

fn tool(args: &[&str], path_env: &Path) -> Output {
    relift_proc::command(env!("CARGO_BIN_EXE_relift-a8img"))
        .args(args)
        .env("PATH", path_env)
        .env_remove(MADS_ENV)
        .stdin(Stdio::null())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .output()
        .expect("the tool runs")
}

fn put(p: impl AsRef<Path>, bytes: impl AsRef<[u8]>) {
    relift_cache::write_if_changed(p.as_ref(), bytes.as_ref()).expect("writable");
}

fn path(p: &Path) -> &str {
    p.to_str().expect("utf-8 path")
}

fn copy_tree(from: &Path, to: &Path) {
    for e in std::fs::read_dir(from).expect("readable") {
        let e = e.expect("entry");
        let dest = to.join(e.file_name());
        if e.file_type().expect("type").is_dir() {
            std::fs::create_dir_all(&dest).expect("mkdir");
            copy_tree(&e.path(), &dest);
        } else {
            let bytes = std::fs::read(e.path()).expect("readable");
            relift_cache::write_if_changed(&dest, &bytes).expect("copy");
        }
    }
}

#[test]
fn vendored_sources_pass_the_check() {
    let n = altirraos::check(&altirraos::vendored()).expect("the vendored tree checks");
    assert_eq!(n, 59);
    let empty = dir("a8os-check-path");
    let out = tool(&["check-os"], &empty);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    assert!(String::from_utf8_lossy(&out.stdout).starts_with("59 AltirraOS 4.40 source files"));
}

#[test]
fn every_marked_file_carries_the_notice() {
    let src = altirraos::vendored();
    for (_, p) in altirraos::listed(&src).expect("listed") {
        let bytes = std::fs::read(src.join(&p)).expect("readable");
        assert_eq!(
            altirraos::has_notice(&bytes),
            !altirraos::UNMARKED.contains(&p.as_str()),
            "{p}"
        );
    }
}

#[test]
fn a_file_without_the_notice_is_rejected() {
    let d = dir("a8os-stripped");
    let src = d.join("src");
    std::fs::create_dir_all(&src).expect("mkdir");
    copy_tree(&altirraos::vendored(), &src);
    let victim = "Kernel/source/Shared/cio.s";
    let text = std::fs::read_to_string(src.join(victim)).expect("readable");
    let stripped = text.replace("this notice are preserved", "this text is kept");
    assert_ne!(text, stripped);
    put(src.join(victim), &stripped);
    let sums = std::fs::read_to_string(src.join("SHA256SUMS")).expect("sums");
    let old = altirraos::listed(&src)
        .expect("listed")
        .into_iter()
        .find(|(_, p)| p == victim)
        .expect("victim listed")
        .0;
    let new = {
        use sha2::Digest;
        sha2::Sha256::digest(stripped.as_bytes())
            .iter()
            .map(|b| format!("{b:02x}"))
            .collect::<String>()
    };
    put(src.join("SHA256SUMS"), sums.replace(&old, &new));
    let err = altirraos::check(&src).expect_err("the stripped file is rejected");
    assert!(
        err.to_string()
            .starts_with(&format!("{victim}: the all-permissive notice is missing")),
        "{err}"
    );
    let out = tool(&["check-os", "--src", path(&src)], &d);
    assert!(!out.status.success());
    assert!(String::from_utf8_lossy(&out.stderr).contains("notice is missing or altered"));

    let gpl = text.replace(
        "without any warranty.",
        "without any warranty. GNU General Public License",
    );
    assert!(!altirraos::has_notice(gpl.as_bytes()));
}

#[test]
fn a_changed_or_extra_file_is_rejected() {
    let d = dir("a8os-changed");
    copy_tree(&altirraos::vendored(), &d);
    put(d.join("extra.s"), b"; stray\n");
    let err = altirraos::check(&d).expect_err("an unlisted file is rejected");
    assert!(err.to_string().contains("extra.s: not listed"), "{err}");
    std::fs::remove_file(d.join("extra.s")).expect("removable");
    let f = d.join("ATBasic/source/util.s");
    let mut bytes = std::fs::read(&f).expect("readable");
    bytes.extend_from_slice(b"\r\n");
    put(&f, bytes);
    let err = altirraos::check(&d).expect_err("a changed file is rejected");
    assert!(err.to_string().contains("util.s: sha256"), "{err}");
}

#[test]
fn build_without_mads_fails_loudly() {
    let empty = dir("a8os-nomads-path");
    let out_dir = dir("a8os-nomads-out");
    let out = tool(&["build-os", "--out", path(&out_dir)], &empty);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert_eq!(out.status.code(), Some(1), "{stderr}");
    assert_eq!(stderr.trim_end(), format!("relift-a8img: {MADS_MISSING}"));
    assert!(stderr.contains("MADS") && stderr.contains("RELIFT_MADS") && stderr.contains("--mads"));
    assert!(out.stdout.is_empty());
    assert_eq!(std::fs::read_dir(&out_dir).expect("readable").count(), 0);

    let missing = empty.join("no-such-mads");
    let out = tool(
        &[
            "build-os",
            "--out",
            path(&out_dir),
            "--mads",
            path(&missing),
        ],
        &empty,
    );
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert_eq!(out.status.code(), Some(1), "{stderr}");
    assert!(stderr.contains(MADS_MISSING), "{stderr}");
    assert!(stderr.contains("no-such-mads"), "{stderr}");
}

#[test]
#[ignore = "needs MADS 2.1.9: set RELIFT_MADS to the MADS executable and run with --ignored"]
fn build_with_mads_makes_the_pinned_images() {
    let mads = altirraos::find_mads(None).expect("MADS is needed for this test");
    let out_dir = dir("a8os-build");
    let built =
        altirraos::build(&altirraos::vendored(), &out_dir, Some(&mads)).expect("the build runs");
    assert_eq!(built.len(), IMAGES.len());
    let sizes: Vec<(&str, u64)> = built
        .iter()
        .map(|b| {
            let len = std::fs::metadata(&b.path).expect("built").len();
            (b.image.name, len)
        })
        .collect();
    assert_eq!(
        sizes,
        [
            ("altirraos-xl.rom", 16384),
            ("altirraos-800.rom", 10240),
            ("atbasic.rom", 8192),
        ]
    );
    let digests: Vec<(&str, String)> = built
        .iter()
        .map(|b| {
            use sha2::Digest;
            let bytes = std::fs::read(&b.path).expect("built");
            let hex = sha2::Sha256::digest(&bytes)
                .iter()
                .map(|x| format!("{x:02x}"))
                .collect::<String>();
            (b.image.name, hex)
        })
        .collect();
    assert_eq!(
        digests,
        [
            (
                "altirraos-xl.rom",
                "b037d8741ee489f7cf92486e2d483b565323abad6c01b25b7ca0cfb97abe07fc".to_string()
            ),
            (
                "altirraos-800.rom",
                "0c8cf40f8101a5330d0618993f1d17c9b937fad4f6a58450ad6f378919fa3eb2".to_string()
            ),
            (
                "atbasic.rom",
                "19fd64377895eb5d4414319855322dd3f860c21fdc1df9adc0e98ab72c540913".to_string()
            ),
        ]
    );
}
