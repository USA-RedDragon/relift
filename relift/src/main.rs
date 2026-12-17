//! The `relift` command.

use std::process::ExitCode;

use clap::{CommandFactory, FromArgMatches};
use configulator::{
    CLIFlagOptions, Configulator, ConfigulatorError, EnvironmentVariableOptions, FileOptions,
    serde_loader,
};

use relift::cli::{Cli, Command};
use relift::settings::Settings;

fn main() -> ExitCode {
    relift_proc::arenas::limit();
    if let Err(e) = relift::paths::enter_pwd() {
        eprintln!("relift: PWD: {e}");
        return ExitCode::FAILURE;
    }
    if let Err(e) = relift::projectfile::refuse_old_file(std::path::Path::new(".")) {
        eprintln!("relift: {e}");
        return ExitCode::FAILURE;
    }
    let loaded = Configulator::<Settings>::new()
        .with_cli_command(Cli::command())
        .with_file(FileOptions {
            paths: vec![relift::projectfile::FILE.into()],
            ..FileOptions::new(serde_loader(relift::projectfile::settings_from_str))
        })
        .with_environment_variables(EnvironmentVariableOptions {
            prefix: "RELIFT_".into(),
            separator: "_".into(),
        })
        .with_cli_flags(CLIFlagOptions {
            separator: ".".into(),
        })
        .load_with_matches();

    let (mut settings, matches) = match loaded {
        Ok(loaded) => loaded,
        Err(ConfigulatorError::CLIError(e)) => e.exit(),
        Err(e) => {
            eprintln!("relift: {e}");
            return ExitCode::FAILURE;
        }
    };
    if let Err(e) = settings.resolve_paths() {
        eprintln!("relift: {e}");
        return ExitCode::FAILURE;
    }
    let cli = match Cli::from_arg_matches(&matches) {
        Ok(cli) => cli,
        Err(e) => e.exit(),
    };
    relift_proc::workers::set_jobs(settings.jobs);
    match relift::library::dispatch(&cli.command, &settings) {
        Ok(true) => return ExitCode::SUCCESS,
        Err(e) => {
            eprintln!("relift {}: {e}", cli.command.name());
            return ExitCode::FAILURE;
        }
        Ok(false) => {}
    }
    let cpu_note = if matches!(cli.command, Command::Build { .. }) {
        match relift::build::keep_cpu(&mut settings) {
            Ok(note) => note,
            Err(e) => {
                eprintln!("relift: {e}");
                return ExitCode::FAILURE;
            }
        }
    } else {
        None
    };
    let mut ui = relift::ui::open(&settings, &cli);
    if let Some(note) = cpu_note {
        ui.note(&relift_progress::Line::new().text(note));
    }
    let result = match &cli.command {
        Command::Import {
            dump,
            update,
            program,
            system_data,
            sysroot,
            extra,
            ..
        } => relift::import::run(
            &settings,
            dump,
            update.as_deref(),
            program.as_deref(),
            system_data.as_deref(),
            (sysroot.as_deref(), extra),
            &mut ui,
        ),
        Command::Build { target, mods, dev, apple_sdk, .. } => {
            apple_sdk.as_deref().map(|p|relift::apple::remember(&settings,target,p)).transpose().and_then(|_|relift::build::run_build(&settings, target, mods, *dev, &mut ui))
        }
        Command::ServeWeb { port } => relift::web_serve::run(*port).map_err(Into::into),
        Command::Push { target, device } => {
            relift::push::run_push(&settings, target, device.as_deref(), &mut ui)
        }
        Command::Run {
            target,
            trace_os,
            trace,
            args,
            ..
        } => match relift::build::run_run(
            &settings,
            target.as_deref(),
            *trace_os,
            trace,
            args,
            &mut ui,
        ) {
            Ok(code) => return ExitCode::from(u8::try_from(code).unwrap_or(1)),
            Err(e) => Err(e),
        },
        Command::Coverage {
            json,
            module,
            unlifted,
            undefined,
        } => {
            use relift::coverage::Rows;
            let rows = match (*unlifted, *undefined) {
                (true, _) => Rows::Unlifted,
                (_, true) => Rows::Undefined,
                _ => Rows::All,
            };
            relift::coverage::run(&settings, *json, rows, module.as_deref(), &mut ui)
        }
        Command::Diff {
            function,
            count,
            skip,
            engine,
            serve,
            flip_read,
        } => match relift::switch::diff::run(
            &settings,
            &relift::switch::diff::Request {
                function: function.as_deref(),
                count: *count,
                skip: *skip,
                engine: engine.as_deref(),
                serve: *serve,
                flip_read: *flip_read,
            },
            &mut ui,
        ) {
            Ok(code) => return ExitCode::from(code),
            Err(e) => Err(e),
        },
        Command::Shaders {
            build_dir,
            check_compile: true,
            device,
            work,
            children,
            threads,
            chunk,
            timeout,
            recorded,
            ..
        } => match relift::switch::shaders::check_compile(
            &settings,
            &relift::switch::shaders::CheckOptions {
                dir: build_dir,
                device: device.as_deref(),
                work: work.as_deref(),
                jobs: *children,
                threads: *threads,
                chunk: *chunk,
                timeout: *timeout,
                recorded: recorded.as_deref(),
            },
        ) {
            Ok(code) => return ExitCode::from(code),
            Err(e) => Err(e),
        },
        Command::Shaders {
            build_dir,
            math,
            trace,
            trace_dir,
            discover,
            ..
        } => relift::switch::shaders::run(
            build_dir,
            math,
            trace.as_deref().zip(trace_dir.as_deref()),
            discover.as_deref(),
            &mut ui,
        ),
        Command::Mods { action } => match action {
            relift::cli::ModsAction::Preview {guest, source, mods} => relift::mods::preview::run(&settings, guest, source.as_deref(), mods, &mut ui),
            relift::cli::ModsAction::List { json } => relift::mods::check::list(*json),
            relift::cli::ModsAction::Check { no_compile } => {
                relift::mods::check::run_check(&settings, *no_compile, &mut ui)
            }
            relift::cli::ModsAction::Verify {
                game,
                update,
                no_build,
            } => relift::mods::check::run_verify(
                &settings,
                game.as_deref(),
                *update,
                *no_build,
                &mut ui,
            ),
        },
        Command::Settings { resources, source, .. } if !resources.is_empty() => {
            relift::resources::describe(&settings, resources, source.as_deref())
        }
        Command::Settings { json, guest, .. } => match guest {
            Some(g) => relift::guest_settings::describe(g),
            None => relift::settings::describe(*json),
        },
        Command::RefreshTrust { .. } => Err("refresh-trust requires a library project".into()),
        Command::Info { binary } => relift::build::run_info(&settings, binary.as_deref()),
        Command::Report {
            file,
            build_dir,
            no_hint,
        } => relift::report::run(
            &settings,
            file,
            build_dir.as_deref(),
            if *no_hint {
                relift::report::HintMode::None
            } else {
                relift::report::HintMode::Add
            },
        ),
        Command::Check { .. } => Err(
            "not implemented yet; `relift diff <function>` compares one function of a Switch project with the reference interpreter, and check/ holds the `relift-check` tool for single instructions"
                .into(),
        ),
        Command::Where { .. } => Err(
            "not implemented yet; a stop report names the module, the guest address and the offset of a miss, and `relift coverage` lists every address as module+offset"
                .into(),
        ),
    };
    match result {
        Ok(()) => {
            ui.complete();
            ExitCode::SUCCESS
        }
        Err(e) => {
            ui.error(&format!("relift {}: {e}", cli.command.name()));
            ExitCode::FAILURE
        }
    }
}
