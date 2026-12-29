//! The Java ME stage: `relift import` of a MIDlet suite, `relift build` of
//! a native program from it, and `relift run`.
//!
//! The import takes the suite's JAR, or its JAD, which names the JAR with
//! `MIDlet-Jar-URL` (a path relative to the JAD; else the JAR beside it with
//! the same base name). It reads both (`relift-java-formats`), refuses a JAR
//! that is not a MIDlet suite, copies them into the project's import
//! directory and writes `relift.toml` with `guest = "java"`, the suite's
//! name, its first MIDlet's class and the screen size it asks for.
//!
//! The build links the suite's classes with the bootstrap class library
//! (`relift-java`), lifts every method to C (a method that does not lift
//! stops the build) and links it with the runtime's core, object model and
//! JVM layers. The program's entry is the library's MIDlet launcher: it
//! constructs the first MIDlet (`MIDlet-1`) and calls its `startApp`; the
//! run ends at `notifyDestroyed`, or when the last thread ends.
//! `getAppProperty` reads the merged JAD and manifest attributes, which
//! the program carries. The program runs headless only: there is no LCDUI
//! and no window yet, so a build for a mobile host, which has no headless
//! main, is refused.

use std::path::{Path, PathBuf};

use relift_java_formats::class::ClassFile;
use relift_java_formats::jar::Jar;
use relift_java_formats::suite::App;
use relift_progress::{Line, Paint, duration, noun};
use relift_stage::{BoxError, Built, Entry, Layers, Package, Stage, Toolkit, Ui};

/// The stage of the guest table.
pub const STAGE: Stage = Stage {
    key: "java",
    label: "Java ME",
    input: "a MIDlet suite (JAR, optional JAD)",
    dev_build: true,
    package: Package::Always,
    sysroot: false,
    commands: false,
    companion: false,
    is_input,
    import: |tk, p, _, ui| import(tk, p, ui),
    build: |tk, mods, release, ui| {
        if !mods.is_empty() {
            return Err("mods are not supported for MIDlet suites yet".into());
        }
        build(tk, release, ui)
    },
    run: |tk, args, ui| run(tk, args, ui),
    check_original: Some(|tk| project(tk).map(drop)),
    wasi: None,
    wasi_command: false,
    root_module: None,
    rom_patches: None,
    runtime_settings: None,
    learned_file: None,
    rom_len: None,
    system_data: None,
    program_check: None,
    mod_includes: None,
};

/// The JAR's file name in the import directory.
const JAR_FILE: &str = "suite.jar";

/// The JAD's file name in the import directory.
const JAD_FILE: &str = "suite.jad";

/// The library class whose `main` starts the MIDlet named by its first
/// argument.
const LAUNCHER: &str = "javax/microedition/midlet/Launcher";

/// The heap of the program, in bytes.
const HEAP: u64 = 16 << 20;

const LAYERS: [&str; 3] = ["core", "cpus/jobj", "cpus/jvm"];

const JAVA_LAYERS: Layers = Layers {
    dirs: &LAYERS,
    lifted_inc: &["core/include", "cpus/jobj/include", "cpus/jvm/include"],
    rt_inc: &[
        "core/include",
        "core",
        "cpus/jobj/include",
        "cpus/jobj",
        "cpus/jvm/include",
        "cpus/jvm",
    ],
    lifted_opt: "-O1",
    lifted_extra_flags: &["-ffp-contract=off", "-fno-fast-math"],
    cache: "java-runtime",
    game_backends: false,
    ..Layers::BASE
};

fn has_extension(path: &Path, ext: &str) -> bool {
    path.extension()
        .and_then(|e| e.to_str())
        .is_some_and(|e| e.eq_ignore_ascii_case(ext))
}

/// Whether `path` is a MIDlet suite's file: a `.jar` archive (the import
/// refuses one that names no MIDlet, with the reason), or a `.jad` that
/// names a MIDlet and whose JAR is found.
#[must_use]
pub fn is_input(path: &Path) -> bool {
    if has_extension(path, "jad") {
        return std::fs::read(path).is_ok_and(|jad| {
            relift_java_formats::manifest::parse_jad(&jad)
                .is_ok_and(|s| s.get("MIDlet-1").is_some())
                && jar_of_jad(path, &jad).is_some()
        });
    }
    has_extension(path, "jar") && Jar::open(path).is_ok()
}

/// The JAR of the JAD at `path` with the text `jad`: `MIDlet-Jar-URL` as a
/// path relative to the JAD's folder (its last path segment when it is a
/// URL), else the `.jar` beside the JAD with its base name.
#[must_use]
pub fn jar_of_jad(path: &Path, jad: &[u8]) -> Option<PathBuf> {
    let dir = path.parent().unwrap_or(Path::new("."));
    let url = relift_java_formats::manifest::parse_jad(jad)
        .ok()
        .and_then(|s| s.get("MIDlet-Jar-URL").map(str::to_owned));
    let named = url.map(|u| {
        if u.contains("://") {
            dir.join(u.rsplit('/').next().unwrap_or_default())
        } else {
            dir.join(u)
        }
    });
    named
        .filter(|p| p.is_file())
        .or_else(|| Some(path.with_extension("jar")).filter(|p| p.is_file()))
}

fn quote(s: &str) -> String {
    toml::Value::String(s.into()).to_string()
}

/// The suite of `jar` and `jad`.
fn read_app(jar: Vec<u8>, jad: Option<&[u8]>) -> Result<App, BoxError> {
    let jar = Jar::from_bytes(jar)?;
    App::read(jar, jad).map_err(|e| e.to_string().into())
}

/// `relift import` of the suite at `path` (a JAR or a JAD) into the
/// project in the working directory.
///
/// # Errors
///
/// The files cannot be read, the JAR is not a MIDlet suite, or the import
/// directory or `relift.toml` cannot be written.
pub fn import(tk: &mut dyn Toolkit, path: &Path, ui: &mut Ui) -> Result<(), BoxError> {
    let (jar_path, jad) = if has_extension(path, "jad") {
        let jad = std::fs::read(path).map_err(|e| format!("{}: {e}", path.display()))?;
        let jar = jar_of_jad(path, &jad).ok_or_else(|| {
            format!(
                "{}: the JAR it names with MIDlet-Jar-URL is not found",
                path.display()
            )
        })?;
        (jar, Some(jad))
    } else {
        (path.to_path_buf(), None)
    };
    let jar = std::fs::read(&jar_path).map_err(|e| format!("{}: {e}", jar_path.display()))?;
    let app = read_app(jar.clone(), jad.as_deref())
        .map_err(|e| format!("{}: {e}", jar_path.display()))?;
    let first = app
        .suite
        .midlets
        .first()
        .ok_or("the suite names no MIDlet")?;
    let out = tk.import_dir(Path::new("."))?;
    std::fs::create_dir_all(&out)?;
    relift_cache::write_if_changed(&out.join(JAR_FILE), &jar)?;
    match &jad {
        Some(j) => {
            relift_cache::write_if_changed(&out.join(JAD_FILE), j)?;
        }
        None => {
            let _ = std::fs::remove_file(out.join(JAD_FILE));
        }
    }
    let source = relift_stage::canonical(&jar_path)?;
    let sha = relift_stage::hex(&relift_stage::sha256(&jar));
    let title = app
        .suite
        .attrs
        .get("MIDlet-Name")
        .unwrap_or(&first.name)
        .to_string();
    let mut text = format!(
        "# The project file, written by relift import.\n\n[game]\nguest = \"java\"\ntitle = {}\nimport_dir = {}\nrom = {}\nrom_sha256 = \"{sha}\"\nmidlet = {}\n",
        quote(&title),
        quote(&out.display().to_string()),
        quote(&source.display().to_string()),
        quote(&first.class),
    );
    if let Some(s) = app.screen {
        text.push_str(&format!("screen = \"{}x{}\"\n", s.width, s.height));
    }
    let wrote = tk.write_stub(Path::new("relift.toml"), &text)?;
    ui.summary(&Line::new().paint(Paint::Green, "imported").text(format!(
        " {title} ({} KiB, {}, MIDlet {}{}), into {}{}, {}",
        jar.len() / 1024,
        noun(app.classes.len() as u64, "class"),
        first.class,
        if jad.is_some() { ", with its JAD" } else { "" },
        out.display(),
        if wrote { "; wrote relift.toml" } else { "" },
        duration(ui.elapsed())
    )));
    Ok(())
}

struct Project {
    app: App,
    title: String,
}

fn project(tk: &dyn Toolkit) -> Result<Project, BoxError> {
    let t = tk.manifest()?;
    let g = t.get("game").ok_or("relift.toml has no [game]")?;
    let input = tk.cartridge(g, JAR_FILE, None)?;
    tk.verify(&input, &input.bytes)?;
    let jad_path = tk.import_dir_of(g.as_table())?.join(JAD_FILE);
    let jad = if input.selected {
        None
    } else {
        std::fs::read(&jad_path).ok()
    };
    let app = read_app(input.bytes, jad.as_deref()).map_err(|e| format!("game.rom: {e}"))?;
    Ok(Project {
        app,
        title: g
            .get("title")
            .and_then(toml::Value::as_str)
            .unwrap_or_default()
            .to_string(),
    })
}

/// The classes of the program: the bootstrap library's, then the suite's
/// that the library does not define (the platform's classes win).
fn classes(app: &App, runtime: &Path) -> Result<Vec<ClassFile>, BoxError> {
    let mut out = relift_java::read_classes(&runtime.join(relift_java::LIBRARY_CLASSES))?;
    let library: std::collections::BTreeSet<String> = out.iter().map(|c| c.name.clone()).collect();
    out.extend(
        app.classes
            .values()
            .filter(|(_, c)| !library.contains(&c.name))
            .map(|(_, c)| c.clone()),
    );
    Ok(out)
}

/// Checks that the suite defines `class` (dotted) with a public no-argument
/// constructor.
fn check_midlet(app: &App, class: &str) -> Result<(), BoxError> {
    let name = class.replace('.', "/");
    let (_, c) = app
        .classes
        .get(&name)
        .ok_or_else(|| format!("MIDlet-1 names {class}, which the JAR does not define"))?;
    let ctor = c
        .methods
        .iter()
        .any(|m| m.name == "<init>" && m.descriptor == "()V" && m.access & 0x0001 != 0);
    if ctor {
        Ok(())
    } else {
        Err(format!("MIDlet {class} has no public constructor without arguments").into())
    }
}

/// `main.c`: the suite's attributes for `getAppProperty`, and `main`, which
/// answers `--relift-info` with the build's self-description and otherwise
/// runs the launcher with the MIDlet's class as its first argument.
fn main_c(app: &App, class: &str) -> String {
    let mut s = String::from(
        "#include <relift/jvm/abi.h>\n#include <relift/finish.h>\n\n#include <stdlib.h>\n#include <string.h>\n\nextern const rl_jvm_image rl_jvm_program;\nextern int relift_info_main(void);\n\nstatic const char *const properties[] = {\n",
    );
    for (k, v) in app.suite.attrs.attrs() {
        s.push_str(&format!(
            "    {}, {},\n",
            relift_guest::c_string(k),
            relift_guest::c_string(v)
        ));
    }
    s.push_str(&format!(
        "    NULL,\n}};\n\nint main(int argc, char **argv)\n{{\n    if (argc > 1 && strcmp(argv[1], \"--relift-info\") == 0)\n        return rl_finish_main(relift_info_main());\n    char **args = calloc((size_t)argc + 2, sizeof *args);\n    if (!args)\n        return 1;\n    args[0] = argv[0];\n    args[1] = {};\n    for (int i = 1; i < argc; i++)\n        args[i + 1] = argv[i];\n    rl_jvm_properties = properties;\n    return rl_finish_main(rl_jvm_main(&rl_jvm_program, {HEAP}u, argc + 1, args));\n}}\n",
        relift_guest::c_string(class)
    ));
    s
}

/// `relift build` of the project in the working directory, for this host
/// or the toolkit's cross target; a `release` build for this host takes
/// the release compiler.
///
/// # Errors
///
/// No import, a mobile target (the program has no window yet), a method
/// that does not lift, a target whose tools are missing, or a failed
/// compile or link.
pub fn build(tk: &mut dyn Toolkit, release: bool, ui: &mut Ui) -> Result<Built, BoxError> {
    let p = project(tk)?;
    if !matches!(tk.entry(), Entry::Main) {
        return Err(
            "the Java ME program runs headless only for now, so it builds for desktop hosts only"
                .into(),
        );
    }
    let first = p
        .app
        .suite
        .midlets
        .first()
        .ok_or("the suite names no MIDlet")?;
    check_midlet(&p.app, &first.class)?;
    let (name, host_out) = tk.project_out()?;
    tk.prepare_cross(&name, 0)?;
    let out = match tk.cross_name() {
        Some(c) => host_out.with_file_name(c),
        None => host_out,
    };
    let cdir = out.join("c");
    std::fs::create_dir_all(&cdir)?;
    ui.title(&format!(
        "relift build: {name} ({}, {}, {})",
        p.title,
        noun(p.app.classes.len() as u64, "class"),
        tk.cross_name().map_or_else(
            || format!("{}-{}", std::env::consts::OS, std::env::consts::ARCH),
            str::to_string
        )
    ));
    let row = ui.row("code");
    ui.begin(row, "lift");
    let built = relift_java::build(classes(&p.app, &tk.runtime_dir()?)?, LAUNCHER)?;
    if built.undefined != 0 {
        return Err(format!("{} instructions are undefined at run time", built.undefined).into());
    }
    let mut files = Vec::new();
    let mut prog = Vec::new();
    for f in &built.files {
        let path = cdir.join(&f.name);
        relift_cache::write_if_changed(&path, f.text.as_bytes())?;
        if f.name == "program.c" {
            prog.push(path);
        } else if f.name.ends_with(".c") {
            files.push(path);
        }
    }
    ui.done(
        row,
        Line::new().text(format!(
            "{}, {} methods lifted, {} native, 0 interpreted",
            noun(built.instructions as u64, "instruction"),
            built.lifted,
            built.natives
        )),
    );
    let main = cdir.join("main.c");
    relift_cache::write_if_changed(&main, main_c(&p.app, &first.class).as_bytes())?;
    prog.push(main);
    let game_settings = tk.game_settings()?;
    let mut doc = tk.document(
        &p.title,
        "java",
        game_settings.clone(),
        &relift_input::native_ports(STAGE.key)?,
    );
    let defaults = tk.take_defaults(&mut doc.settings.runtime)?;
    tk.stamp(&mut doc)?;
    prog.push(tk.write_info(&cdir, &doc)?);
    let label = doc.identity.title(&[]).unwrap_or(&p.title).to_string();
    prog.extend(tk.winres(&cdir, &label, doc.identity.icon.as_ref())?);
    let settings_c = cdir.join("game_settings.c");
    relift_cache::write_if_changed(
        &settings_c,
        tk.settings_c(&game_settings, &defaults).as_bytes(),
    )?;
    prog.push(settings_c);
    let screenfx_llvm = tk.compile((&out, &cdir), (&files, &prog), &JAVA_LAYERS, release, ui)?;
    let exe = out.join(tk.program());
    ui.summary(&Line::new().paint(Paint::Green, "built").text(format!(
        " {} methods lifted, {} instructions, 0 interpreted, {} in all",
        built.lifted,
        built.instructions,
        duration(ui.elapsed())
    )));
    ui.summary(&Line::new().text(format!("  output: {}", exe.display())));
    Ok(Built {
        exe,
        source: PathBuf::new(),
        title: label,
        screenfx_llvm,
    })
}

/// `relift run`: builds, then runs the program with `args`. Returns the
/// exit code.
///
/// # Errors
///
/// As [`build`], or the program cannot start.
pub fn run(tk: &mut dyn Toolkit, args: &[String], ui: &mut Ui) -> Result<i32, BoxError> {
    let built = build(tk, false, ui)?;
    let status = relift_proc::command(&built.exe).args(args).status()?;
    Ok(status.code().unwrap_or(128))
}

#[cfg(test)]
mod tests {
    use std::path::PathBuf;

    fn fixtures() -> PathBuf {
        PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("tests/fixtures")
    }

    #[test]
    fn the_fixture_suite_is_an_input_by_its_jar_and_its_jad() {
        let fx = fixtures();
        assert!(super::is_input(&fx.join("hello.jar")));
        assert!(super::is_input(&fx.join("hello.jad")));
        assert!(!super::is_input(&fx.join("build.sh")));
        let jad = std::fs::read(fx.join("hello.jad")).unwrap();
        assert_eq!(
            super::jar_of_jad(&fx.join("hello.jad"), &jad),
            Some(fx.join("hello.jar"))
        );
    }

    #[test]
    fn a_jar_without_a_midlet_is_refused() {
        let jar = std::fs::read(
            PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../formats/tests/fixtures/ops-v45.jar"),
        )
        .unwrap();
        let e = super::read_app(jar, None).expect_err("not a MIDlet suite");
        assert!(e.to_string().contains("MIDlet-1"), "{e}");
    }

    #[test]
    fn the_program_carries_the_merged_attributes_and_starts_the_midlet() {
        let fx = fixtures();
        let jar = std::fs::read(fx.join("hello.jar")).unwrap();
        let jad = std::fs::read(fx.join("hello.jad")).unwrap();
        let app = super::read_app(jar, Some(&jad)).unwrap();
        let class = &app.suite.midlets[0].class;
        super::check_midlet(&app, class).unwrap();
        let c = super::main_c(&app, class);
        assert!(c.contains("\"Fixture-Greeting\", "), "{c}");
        assert!(c.contains(&format!("args[1] = \"{class}\";")), "{c}");
    }
}
