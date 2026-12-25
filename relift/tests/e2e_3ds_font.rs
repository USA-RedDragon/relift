//! End to end for the Nintendo 3DS shared font: a libctru program, compiled
//! at test time with devkitARM from the C source below (no binaries are
//! committed), maps the shared font through `fontEnsureMapped` (APT
//! GetSharedFont and svcMapMemoryBlock), reads its metrics and glyphs
//! through libctru's font API and prints them with svcOutputDebugString. The
//! test compares them with the font relift builds from its own glyph source
//! (`relift_3ds_formats::sysfont`), and checks the exit status and that no
//! stop report was written. A second run names a user font in
//! `relift.toml` (`game.font`): a synthetic dump in the console's shared
//! block form, built by relift's own BCFNT writer with other metrics, which
//! the program must read instead, and the build must pin. Skipped with a
//! note without clang or devkitARM.

mod tiny;

use relift_3ds_formats::sysfont;
use std::path::PathBuf;

const SOURCE: &str = r#"
#include <3ds.h>
#include <stdio.h>
#include <string.h>

static void say(const char *s) { svcOutputDebugString(s, strlen(s)); }

int main(void)
{
    char b[256];
    Result r = fontEnsureMapped();
    snprintf(b, sizeof b, "mapped %08lx\n", (unsigned long)r);
    say(b);
    CFNT_s *f = fontGetSystemFont();
    if (!f)
        return 1;
    FINF_s *fi = fontGetInfo(f);
    TGLP_s *t = fontGetGlyphInfo(f);
    snprintf(b, sizeof b, "magic %.4s at %08lx\n", (const char *)&f->signature, (unsigned long)(u32)f);
    say(b);
    snprintf(b, sizeof b, "finf %u %u %u %u %u %u\n", fi->lineFeed, fi->height, fi->width, fi->ascent, fi->alterCharIndex, fi->encoding);
    say(b);
    snprintf(b, sizeof b, "tglp %u %u %u %u %u %u %u %u %u %u\n", t->cellWidth, t->cellHeight, t->baselinePos, t->maxCharWidth,
             t->nSheets, t->sheetFmt, t->nRows, t->nLines, t->sheetWidth, t->sheetHeight);
    say(b);
    snprintf(b, sizeof b, "sheet %lu %lu\n", (unsigned long)((u32)fontGetGlyphSheetTex(f, 0) % 0x80), (unsigned long)t->sheetSize);
    say(b);
    static const u32 codes[] = { 0x20, 0x41, 0x69, 0x7E, 0xE9, 0xFF, 0x20AC, 0x3042 };
    for (unsigned i = 0; i < sizeof codes / sizeof codes[0]; i++) {
        int g = fontGlyphIndexFromCodePoint(f, codes[i]);
        charWidthInfo_s *w = fontGetCharWidthInfo(f, g);
        snprintf(b, sizeof b, "U+%04lX %d %d %u %u\n", (unsigned long)codes[i], g, w->left, w->glyphWidth, w->charWidth);
        say(b);
    }
    return 0;
}
"#;

fn devkit() -> Option<PathBuf> {
    let root = std::env::var_os("DEVKITPRO")
        .map(PathBuf::from)
        .unwrap_or_else(|| PathBuf::from("/opt/devkitpro"));
    let ok = root.join("devkitARM/bin/arm-none-eabi-gcc").is_file()
        && root.join("tools/bin/3dsxtool").is_file()
        && root.join("libctru/lib/libctru.a").is_file();
    ok.then_some(root)
}

fn user_font() -> relift_3ds_formats::bcfnt::Font {
    let mut f = sysfont::build(sysfont::GLYPHS).expect("the glyph source builds");
    f.line_feed = 23;
    f.ascent = 15;
    f
}

fn expected(f: &relift_3ds_formats::bcfnt::Font) -> String {
    let s = &f.sheets;
    let mut e = String::from("mapped 00000000\nmagic CFNU at 18000080\n");
    e += &format!(
        "finf {} {} {} {} {} {}\n",
        f.line_feed, f.height, f.width, f.ascent, f.alter_char, f.encoding
    );
    e += &format!(
        "tglp {} {} {} {} {} {} {} {} {} {}\n",
        s.cell_width,
        s.cell_height,
        s.baseline,
        s.max_char_width,
        s.data.len(),
        s.format,
        s.per_row,
        s.rows,
        s.width,
        s.height
    );
    e += &format!("sheet 0 {}\n", s.data[0].len());
    for code in [0x20, 0x41, 0x69, 0x7E, 0xE9, 0xFF, 0x20AC, 0x3042] {
        let g = f.glyph_index(code).expect("a glyph");
        let w = f.char_width(g);
        e += &format!(
            "U+{code:04X} {g} {} {} {}\n",
            w.left, w.glyph_width, w.char_width
        );
    }
    e
}

#[test]
fn a_libctru_program_reads_relifts_own_shared_font() {
    let f = sysfont::build(sysfont::GLYPHS).expect("the glyph source builds");
    run_font("e2e-3ds-font", None, &expected(&f));
}

#[test]
fn a_libctru_program_reads_the_users_shared_font_named_in_relift_toml() {
    let f = user_font();
    let (bytes, ptrs) = f.layout();
    let dump = relift_3ds_formats::synth::shared_font_block(
        &bytes,
        &ptrs,
        2,
        relift_3ds_formats::shared_font::CONSOLE_BASE,
    );
    let project = run_font("e2e-3ds-user-font", Some(&dump), &expected(&f));
    if let Some(project) = project {
        let toml = std::fs::read_to_string(project.join("relift.toml")).expect("relift.toml");
        let sha = relift_stage::hex(&relift_stage::sha256(&dump));
        assert!(toml.contains(&format!("font_sha256 = \"{sha}\"")), "{toml}");
    }
}

/// Builds and runs the font program, with the dump `user` named as
/// `game.font` when given; returns the project dir, or `None` when a tool
/// is missing.
fn run_font(name: &str, user: Option<&[u8]>, want: &str) -> Option<PathBuf> {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return None;
    }
    let Some(dkp) = devkit() else {
        relift_build::skip_test("no devkitARM and libctru (devkitPro)");
        return None;
    };
    let root = tiny::scratch(name);
    let project = root.join("font");
    std::fs::create_dir_all(&project).expect("the project dir is creatable");
    let src = root.join("font.c");
    let elf = root.join("font.elf");
    let image = root.join("font.3dsx");
    relift_cache::write_if_changed(&src, SOURCE.as_bytes()).expect("the source is writable");
    let out = relift_proc::command(dkp.join("devkitARM/bin/arm-none-eabi-gcc"))
        .args([
            "-O2",
            "-march=armv6k",
            "-mtune=mpcore",
            "-mfloat-abi=hard",
            "-mtp=soft",
        ])
        .arg("-D__3DS__")
        .arg(format!("-I{}", dkp.join("libctru/include").display()))
        .arg("-specs=3dsx.specs")
        .arg(&src)
        .arg(format!("-L{}", dkp.join("libctru/lib").display()))
        .args(["-lctru", "-lm", "-o"])
        .arg(&elf)
        .output()
        .expect("arm-none-eabi-gcc runs");
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let out = relift_proc::command(dkp.join("tools/bin/3dsxtool"))
        .arg(&elf)
        .arg(&image)
        .output()
        .expect("3dsxtool runs");
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let cache = root.join("cache").display().to_string();
    let image = image.display().to_string();
    let out = tiny::relift(&project, &["--cache-dir", &cache, "import", &image]);
    let err = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{err}");
    if let Some(dump) = user {
        let file = root.join("my font dump.bin");
        relift_cache::write_if_changed(&file, dump).expect("the dump is writable");
        let manifest = project.join("relift.toml");
        let text = std::fs::read_to_string(&manifest).expect("relift.toml");
        let text = format!(
            "{text}font = {}\n",
            toml::Value::String(file.display().to_string())
        );
        relift_cache::write_if_changed(&manifest, text.as_bytes()).expect("relift.toml");
    }
    let out = tiny::relift(&project, &["--cache-dir", &cache, "-j", "4", "build"]);
    let err = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{err}");
    let host = root.join("cache/projects/font/build/host");
    let reports = root.join("reports");
    let out = relift_proc::command(host.join(format!("font{}", std::env::consts::EXE_SUFFIX)))
        .args(["--headless", "--debug-out", "-"])
        .env("RELIFT_REPORT_DIR", &reports)
        .output()
        .expect("the program runs");
    let stdout = String::from_utf8_lossy(&out.stdout);
    let err = String::from_utf8_lossy(&out.stderr);
    assert_eq!(out.status.code(), Some(0), "{stdout}{err}");
    assert_eq!(stdout, want, "{err}");
    let left = std::fs::read_dir(&reports).map_or(0, Iterator::count);
    assert_eq!(left, 0, "{err}");
    Some(project)
}
