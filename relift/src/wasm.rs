//! WebAssembly projects share the desktop compiler and runtime cache.

use crate::{
    cross,
    guests::Built,
    import::BoxError,
    layers::{Layers, compile_layers},
    settings::Settings,
    ui::Ui,
};
use relift_progress::Line;
use std::io::Read;
use std::path::{Path, PathBuf};

const INCLUDE: &[&str] = &["core/include", "cpus/wasm/include", "cpus/wasm"];
const HOST: Layers = Layers {
    source_manifest: relift_wasm::NATIVE_RUNTIME_SOURCES,
    files: &["guests/wasm/run/module.c"],
    lifted_inc: INCLUDE,
    rt_inc: INCLUDE,
    cache: "wasm-runtime",
    release_compiler: false,
    game_backends: false,
    ..Layers::BASE
};

const WASI: Layers = Layers {
    files: &[
        relift_wasm::wasi::NATIVE_BRIDGE_SOURCE,
        "guests/wasm/run/threads.c",
        "guests/wasm/run/module.c",
    ],
    rt_inc: &[
        "core/include",
        "cpus/wasm/include",
        "cpus/wasm",
        "third_party/libuv/include",
        "third_party/uvwasi/include",
    ],
    rt_defines: |_| vec!["-DRL_WASM_WASI".into()],
    runtime_extra: Some(wasi_sources),
    windows_system_libs: &[
        "-lpsapi",
        "-luser32",
        "-ladvapi32",
        "-lntdll",
        "-lbcryptprimitives",
        "-lpowrprof",
        "-liphlpapi",
        "-ldbghelp",
        "-lole32",
        "-lshell32",
    ],
    ..HOST
};

fn wasi_sources(
    ctx: &relift_stage::RuntimeCtx<'_>,
) -> Result<Vec<relift_build::Compile>, BoxError> {
    use relift_wasm::wasi::{UVWASI, uv};
    let tp = ctx.rt.join("third_party");
    let mut flags = vec![
        "-std=gnu11".into(),
        "-O2".into(),
        format!("-I{}", tp.join("libuv/include").display()),
        format!("-I{}", tp.join("libuv/src").display()),
        format!("-I{}", tp.join("uvwasi/include").display()),
    ];
    let defs: &[&str] = match ctx.os {
        "windows" => &["-DWIN32_LEAN_AND_MEAN", "-D_WIN32_WINNT=0x0A00"],
        "macos" => &[
            "-D_DARWIN_UNLIMITED_SELECT=1",
            "-D_DARWIN_USE_64_BIT_INODE=1",
        ],
        _ => &[
            "-D_GNU_SOURCE",
            "-D_FILE_OFFSET_BITS=64",
            "-D_LARGEFILE_SOURCE",
        ],
    };
    flags.extend(defs.iter().copied().map(String::from));
    let sources = uv(ctx.os).ok_or("unsupported WASI host")?;
    let mut compiles = Vec::new();
    for (lib, files) in [("libuv", sources.as_slice()), ("uvwasi", UVWASI)] {
        for name in files {
            let stem = Path::new(lib).join("src").join(name);
            compiles.push(relift_build::Compile {
                src: tp.join(&stem).with_extension("c"),
                obj: ctx.rt_dir.join("obj").join(&stem).with_extension("o"),
                flags: flags.clone(),
                pool: None,
                stage: 0,
            });
        }
    }
    if let Some(src) = relift_wasm::wasi::platform_bridge(ctx.os) {
        compiles.push(relift_build::Compile {
            src: ctx.rt.join(src),
            obj: ctx.rt_dir.join("obj").join(src).with_extension("o"),
            flags,
            pool: None,
            stage: 0,
        });
    }
    Ok(compiles)
}

fn gpu_import(
    name: &str,
    params: &[relift_wasm_formats::ValType],
    results: &[relift_wasm_formats::ValType],
) -> bool {
    use relift_wasm_formats::ValType::{I32, I64};
    let (arity, ret): (usize, &[_]) = match name {
        "wgpuCreateInstance" => (1, &[I32]),
        "wgpuInstanceRequestAdapter" => (3, &[I64]),
        "wgpuAdapterRequestDevice" => (3, &[I64]),
        "wgpuDeviceGetQueue" => (1, &[I32]),
        "wgpuDeviceCreateTexture" => (2, &[I32]),
        "wgpuTextureCreateView" => (2, &[I32]),
        "wgpuDeviceCreateShaderModule" => (2, &[I32]),
        "wgpuDeviceCreateRenderPipeline" => (2, &[I32]),
        "wgpuDeviceCreateBuffer" => (2, &[I32]),
        "wgpuDeviceCreateCommandEncoder" => (2, &[I32]),
        "wgpuCommandEncoderBeginRenderPass" => (2, &[I32]),
        "wgpuRenderPassEncoderSetPipeline" => (2, &[]),
        "wgpuRenderPassEncoderDraw" => (5, &[]),
        "wgpuRenderPassEncoderEnd" => (1, &[]),
        "wgpuCommandEncoderCopyTextureToBuffer" => (4, &[]),
        "wgpuCommandEncoderFinish" => (2, &[I32]),
        "wgpuQueueSubmit" => (3, &[]),
        "wgpuBufferMapAsync" => (5, &[I64]),
        "wgpuBufferGetConstMappedRange" => (3, &[I32]),
        "wgpuBufferUnmap"
        | "wgpuInstanceRelease"
        | "wgpuAdapterRelease"
        | "wgpuDeviceRelease"
        | "wgpuQueueRelease"
        | "wgpuTextureRelease"
        | "wgpuTextureViewRelease"
        | "wgpuShaderModuleRelease"
        | "wgpuRenderPipelineRelease"
        | "wgpuBufferRelease"
        | "wgpuCommandEncoderRelease"
        | "wgpuRenderPassEncoderRelease"
        | "wgpuCommandBufferRelease" => (1, &[]),
        _ => return false,
    };
    results == ret
        && params.len() == arity
        && params.iter().enumerate().all(|(i, p)| {
            *p == if name == "wgpuBufferMapAsync" && i == 1 {
                I64
            } else {
                I32
            }
        })
}

fn layers(bytes: &[u8]) -> Result<Layers, BoxError> {
    let module =
        relift_wasm_formats::parse(bytes).map_err(|e| format!("invalid WebAssembly: {e:?}"))?;
    use relift_wasm_formats::{ExportKind, ImportKind, ValType::I32};
    let mut shared = false;
    let mut spawn = false;
    let mut gpu = false;
    for i in &module.imports {
        match (i.module.as_str(), i.name.as_str(), &i.kind) {
            ("wasi_snapshot_preview1", _, ImportKind::Func(_)) => (),
            ("env", name, ImportKind::Func(idx))
                if gpu_import(
                    name,
                    &module.types[*idx as usize].params,
                    &module.types[*idx as usize].results,
                ) =>
            {
                gpu = true
            }
            ("env", "memory", ImportKind::Memory(m)) if m.shared => shared = true,
            ("wasi", "thread-spawn", ImportKind::Func(idx)) => {
                let ty = &module.types[*idx as usize];
                if ty.params != [I32] || ty.results != [I32] {
                    return Err("wasi.thread-spawn must have type (i32) -> i32".into());
                }
                spawn = true;
            }
            _ => {
                return Err(
                    format!("unsupported WebAssembly import {}.{}", i.module, i.name).into(),
                );
            }
        }
    }
    if spawn {
        let valid = module.exports.iter().any(|e| {
            if e.name != "wasi_thread_start" || e.kind != ExportKind::Func {
                return false;
            }
            let ty = module.func_type(e.index);
            ty.params == [I32, I32] && ty.results.is_empty()
        });
        if !shared || !valid {
            return Err(
                "wasi.thread-spawn requires shared env.memory and wasi_thread_start(i32, i32)"
                    .into(),
            );
        }
    }
    if gpu {
        if shared {
            return Err("WebGPU commands require unshared memory".into());
        }
        return Ok(Layers {
            files: &[
                relift_wasm::wasi::NATIVE_BRIDGE_SOURCE,
                "guests/wasm/run/module.c",
                "guests/wasm/run/gpu.c",
            ],
            rt_inc: &[
                "core/include",
                "cpus/wasm/include",
                "cpus/wasm",
                "third_party/libuv/include",
                "third_party/uvwasi/include",
                "third_party/wgpu-native/ffi",
                "third_party/wgpu-native/ffi/webgpu-headers",
            ],
            rt_defines: |_| vec!["-DRL_WASM_WASI".into(), "-DRL_WASM_GPU".into()],
            libraries: Some(|_, _, _, _| {
                let lib = std::env::var_os("RELIFT_WGPU_NATIVE").ok_or(
                    "set RELIFT_WGPU_NATIVE to the wgpu-native v29.0.1.1 static library for this target",
                )?;
                Ok(vec![std::fs::canonicalize(lib)?])
            }),
            ..WASI
        });
    }
    if module.imports.is_empty() {
        Ok(HOST)
    } else {
        Ok(WASI)
    }
}

pub(crate) fn is_module(path: &Path) -> bool {
    let mut magic = [0; 4];
    path.is_file()
        && std::fs::File::open(path)
            .and_then(|mut f| f.read_exact(&mut magic))
            .is_ok()
        && magic == *b"\0asm"
}

pub(crate) fn import(settings: &Settings, path: &Path, ui: &mut Ui) -> Result<(), BoxError> {
    let bytes = std::fs::read(path)?;
    layers(&bytes)?;
    let dir = crate::import::import_dir(settings, Path::new("."))?;
    std::fs::create_dir_all(&dir)?;
    relift_cache::write_if_changed(&dir.join("module.wasm"), &bytes)?;
    let value = toml::Value::String(crate::import::import_dir_value(settings, &dir)?);
    let stub = format!("[game]\nguest = \"wasm\"\ngame = false\nimport_dir = {value}\n");
    crate::projectfile::write_stub(Path::new("relift.toml"), &stub)?;
    ui.summary(&Line::new().text(format!("Imported {}", path.display())));
    Ok(())
}

pub(crate) fn build(
    settings: &Settings,
    mods: &[PathBuf],
    release: bool,
    target: Option<cross::Target>,
    ui: &mut Ui,
) -> Result<Built, BoxError> {
    let name = match target {
        Some(cross::Target::Android(t)) => Some(t.name),
        Some(cross::Target::Ios(_)) => return Err("no iOS command launcher".into()),
        None => None,
    };
    build_command(settings, mods, release, name, ui)
}

fn command(settings: &Settings, name: &str) -> Result<crate::layers::CommandTarget, BoxError> {
    let stem = crate::progname::stem();
    let (compiler, os, libs, program) = if let Some(t) = crate::android::target(name) {
        let ndk = crate::android::Ndk::find_command(settings, t)?;
        let mut compiler = ndk.compiler(settings, t)?;
        compiler.args.push(
            if t.abi == "x86_64" {
                "-march=x86-64"
            } else {
                "-mcpu=generic"
            }
            .into(),
        );
        (
            compiler,
            "android",
            vec!["-lm", "-ldl", "-Wl,-z,max-page-size=16384"],
            stem,
        )
    } else {
        let (triple, os, libs, program) = match name {
            "windows-x64" | "windows-arm64" => (
                if name == "windows-x64" {
                    "x86_64-windows-gnu"
                } else {
                    "aarch64-windows-gnu"
                },
                "windows",
                vec!["-lpthread", "-lws2_32", "-luserenv"],
                format!("{stem}.exe"),
            ),
            "macos-arm64" => ("aarch64-macos", "macos", vec!["-lm"], stem),
            _ => return Err(format!("unsupported WebAssembly command target {name}").into()),
        };
        let zig = crate::build::tool(&settings.toolchain.zig, "zig")
            .ok_or("cross commands require zig")?;
        (
            crate::build::Compiler::plain(vec![
                relift_build::compiler_path(&zig)?,
                "cc".into(),
                "-target".into(),
                triple.into(),
                if name == "windows-x64" {
                    "-mcpu=x86_64"
                } else {
                    "-mcpu=generic"
                }
                .into(),
            ]),
            os,
            libs,
            program,
        )
    };
    Ok(crate::layers::CommandTarget {
        compiler,
        os,
        libs: libs.into_iter().map(String::from).collect(),
        program,
    })
}

pub(crate) fn build_command(
    settings: &Settings,
    mods: &[PathBuf],
    release: bool,
    name: Option<&str>,
    ui: &mut Ui,
) -> Result<Built, BoxError> {
    if !mods.is_empty() {
        return Err("WebAssembly does not support mods".into());
    }
    let (title, mut out) = crate::build::project_out(settings)?;
    let target = name.map(|n| command(settings, n)).transpose()?;
    if let Some(n) = name {
        out.set_file_name(n);
    }
    let dir = out.join("c");
    std::fs::create_dir_all(&dir)?;
    let source = crate::build::import_dir(settings)?.join("module.wasm");
    let bytes = std::fs::read(&source)?;
    ui.title(&format!("relift build: {title} (WebAssembly)"));
    let mut host = layers(&bytes)?;
    host.command = target;
    let os = host.command.as_ref().map_or(std::env::consts::OS, |c| c.os);
    let built = relift_wasm::build(&bytes, "m")?;
    if let Some((pc, reason)) = built.failed.first() {
        return Err(format!("WebAssembly instruction at {pc:#x} not lifted: {reason}").into());
    }
    let mut files = Vec::new();
    for f in built.files {
        let path = dir.join(f.name);
        relift_cache::write_if_changed(&path, f.text.as_bytes())?;
        if path.extension().is_some_and(|ext| ext == "c") {
            files.push(path);
        }
    }
    let module = dir.join("module.c");
    relift_cache::write_if_changed(&module, built.module_c.as_bytes())?;
    let screenfx_llvm = compile_layers(
        settings,
        &out,
        &dir,
        (&files, &[module]),
        (&host, &[]),
        (release, None),
        ui,
    )?;
    let exe = out.join(
        host.command
            .map_or_else(crate::progname::program, |c| c.program),
    );
    if release && os == "windows" {
        crate::runtime_notices::beside(&exe, screenfx_llvm)?;
    }
    ui.summary(&Line::new().text(format!("  output: {}", exe.display())));
    Ok(Built {
        exe,
        source,
        title,
        cross: None,
        screenfx_llvm,
    })
}

pub(crate) fn run(settings: &Settings, args: &[String], ui: &mut Ui) -> Result<i32, BoxError> {
    let built = build(settings, &[], false, None, ui)?;
    let status = relift_proc::command(&built.exe).args(args).status()?;
    Ok(status.code().unwrap_or(128))
}

#[cfg(test)]
mod tests {
    use super::gpu_import;
    use relift_wasm_formats::ValType::{I32, I64};

    #[test]
    fn gpu_release_imports_are_typed() {
        assert!(gpu_import("wgpuBufferRelease", &[I32], &[]));
        assert!(gpu_import("wgpuCommandBufferRelease", &[I32], &[]));
        assert!(!gpu_import("wgpuBufferRelease", &[I64], &[]));
        assert!(!gpu_import("wgpuUnknownRelease", &[I32], &[]));
    }
}
