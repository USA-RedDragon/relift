//! The game's own settings: the `[settings.<key>]` tables of `relift.toml`,
//! the C that declares them to the runtime, and the build-time check that
//! every `relift_setting_*` read in an override names a declared key of the
//! matching type (design 006).
//!
//! ```toml
//! [settings.fast_text]
//! type = "bool"          # bool, int, float, enum, string, key_binding, action (a button)
//! label = "Fast text"
//! description = "Skips the text scroll."
//! default = false
//! apply = "live"         # changeable while the game runs, at frame boundaries
//!
//! [settings.scale]
//! type = "int"
//! default = 2
//! min = 1
//! max = 4
//! step = 1
//!
//! [settings.speed]
//! type = "enum"
//! choices = ["slow", "fast"]
//! choice_labels = ["Slow", "Fast"]          # the player's words for each choice
//! choice_help = ["As on the console", ""]   # one short line per choice, "" for none
//! help = "How fast the text scrolls"        # one short line under the label
//! page = "Game"                             # the settings screen's page that holds it
//! order = 10                                # its place on the page, smallest first
//! audience = "player"                       # player, advanced (the Advanced page) or debug (never shown)
//! hosts = ["desktop", "android"]            # where the screen shows it; absent: every host
//! section = "Text"                          # the heading it shows under on its page
//! mod = "fast_text"                         # a bundled mod's own row: shown only while that mod is on
//! ```
//!
//! The settings screen of every host reads only these fields, so a setting's
//! words and place are written once, here or in its runtime declaration.
//!
//! A key binding's value is a comma separated list of host inputs such as
//! `"gamepad:south,key:z"` (see docs/reference/input.md). The keys `bind.<port>.<control>`
//! belong to the runtime, which declares one for every port control.

use std::collections::BTreeSet;
use std::fmt::Write as _;
use std::path::{Path, PathBuf};

use relift_info::{Apply, Audience, Scope, Setting, SettingKind, SettingUi};
use serde_json::Value;

use crate::import::BoxError;

/// The reads an override can make, with the setting type each needs.
const READS: [(&str, &str); 11] = [
    ("relift_setting_is", "enum"),
    ("relift_setting_bool", "bool"),
    ("relift_setting_int", "int"),
    ("relift_setting_float", "float"),
    ("relift_setting_enum", "enum"),
    ("relift_setting_str", "string"),
    ("relift_setting_binding", "key_binding"),
    ("relift_setting_binding_value", "key_binding"),
    ("relift_input_claim", "key_binding"),
    ("relift_input_unclaim", "key_binding"),
    ("relift_setting_pressed", "action"),
];

/// Whether `key` is a valid setting key: lowercase letters, digits, `_` and
/// `.`, starting with a letter.
#[must_use]
pub fn key_ok(key: &str) -> bool {
    relift_stage::key_ok(key)
}

/// The name of a setting's type.
#[must_use]
pub fn type_name(kind: &SettingKind) -> &'static str {
    match kind {
        SettingKind::Bool => "bool",
        SettingKind::Int { .. } => "int",
        SettingKind::Float { .. } => "float",
        SettingKind::Enum { .. } => "enum",
        SettingKind::String => "string",
        SettingKind::KeyBinding => "key_binding",
        SettingKind::Action { .. } => "action",
    }
}

/// The settings screen's fields of a runtime setting (its page, words and audience), equal to its C declaration.
#[must_use]
pub fn runtime_ui(key: &str) -> SettingUi {
    let v = |s: &[&str]| s.iter().map(|x| (*x).to_string()).collect::<Vec<_>>();
    let ui = |audience,
              page: &str,
              order,
              hosts: &[&str],
              scope,
              help: &str,
              labels: &[&str],
              chelp: &[&str]| SettingUi {
        choice_labels: v(labels),
        choice_help: v(chelp),
        audience,
        page: page.into(),
        order,
        hosts: v(hosts),
        scope,
        help: help.into(),
        guests: Vec::new(),
        section: String::new(),
        owner: String::new(),
        shown_when: String::new(),
        locked_when: String::new(),
        locked_note: String::new(),
        number_format: String::new(),
    };
    let switch = |mut u: SettingUi| {
        u.guests = vec!["switch".into()];
        u
    };
    match key {
        "video.frame_limit" => ui(
            Audience::Player,
            "Graphics",
            21,
            &[],
            Scope::Game,
            "Never draw more pictures per second than this",
            &["No limit", "30 fps", "60 fps", "120 fps"],
            &[],
        ),
        "video.frame_generation" => ui(
            Audience::Player,
            "Graphics",
            7,
            &[],
            Scope::Game,
            "Adds frames between the game's own for smoother motion",
            &["Off", "Automatic", "2x"],
            &[
                "Shows only the frames the game draws",
                "Adds a frame whenever the screen would repeat one",
                "Adds one frame between each pair the game draws",
            ],
        ),
        "video.window_size" => ui(
            Audience::Player,
            "Graphics",
            35,
            &["desktop"],
            Scope::Game,
            "The size the window opens at",
            &[
                "Automatic",
                "1280 x 720",
                "1600 x 900",
                "1920 x 1080",
                "2560 x 1440",
            ],
            &[],
        ),
        "audio.volume" => ui(
            Audience::Player,
            "Sound",
            10,
            &[],
            Scope::Game,
            "This game's volume",
            &[],
            &[],
        ),
        "audio.output" => ui(
            Audience::Player,
            "Sound",
            20,
            &[],
            Scope::Game,
            "Where the sound plays",
            &[],
            &[],
        ),
        "audio.mute_background" => ui(
            Audience::Player,
            "Sound",
            30,
            &["desktop"],
            Scope::Game,
            "When another window is in front",
            &[],
            &[],
        ),
        "audio.pad_volume" => ui(
            Audience::Player,
            "Sound",
            40,
            &[],
            Scope::Game,
            "How loud the controller's speaker plays",
            &[],
            &[],
        ),
        "audio.pad_sync" => ui(
            Audience::Player,
            "Sound",
            50,
            &[],
            Scope::Game,
            "Lines up the controller with the game's output",
            &[],
            &[],
        ),
        "audio.pad_output" => ui(Audience::Advanced, "", 0, &[], Scope::Game, "", &[], &[]),
        "audio.source_trace" => ui(Audience::Debug, "", 0, &[], Scope::Game, "", &[], &[]),
        "input.rumble_strength" => ui(
            Audience::Player,
            "Controls",
            70,
            &[],
            Scope::Game,
            "How strong the vibration is",
            &[],
            &[],
        ),
        "system.console_mode" => ui(
            Audience::Player,
            "Graphics",
            45,
            &[],
            Scope::Game,
            "Lighter on the GPU in handheld mode, sharper on a TV",
            &["Handheld mode", "TV mode (docked)"],
            &[
                "Lighter on the GPU. The picture the game draws for the console's own screen",
                "Sharper picture. Needs a stronger GPU",
            ],
        ),
        "system.language" => ui(
            Audience::Player,
            "Console",
            20,
            &[],
            Scope::Game,
            "The language the game shows",
            &[
                "Japanese",
                "American English",
                "French",
                "German",
                "Italian",
                "Spanish",
                "Chinese",
                "Korean",
                "Dutch",
                "Portuguese",
                "Russian",
                "Taiwanese",
                "British English",
                "Canadian French",
                "Latin American Spanish",
                "Simplified Chinese",
                "Traditional Chinese",
                "Brazilian Portuguese",
            ],
            &[],
        ),
        "picture.screen_shader" => ui(
            Audience::Debug,
            "",
            0,
            &[],
            Scope::Game,
            "Changes the game picture without affecting menus or counters",
            &[],
            &[],
        ),
        "picture.screen_shader_strength" => ui(
            Audience::Debug,
            "",
            0,
            &[],
            Scope::Game,
            "Blend the effect with the original picture",
            &[],
            &[],
        ),
        "nfc.tag" => ui(Audience::Player, "NFC", 10, &[], Scope::Game, "", &[], &[]),
        "nfc.tap" => ui(Audience::Player, "NFC", 20, &[], Scope::Game, "", &[], &[]),
        "nfc.remove" => ui(Audience::Player, "NFC", 30, &[], Scope::Game, "", &[], &[]),
        "menu.shortcut" => ui(
            Audience::Player,
            "Controls",
            130,
            &["desktop"],
            Scope::Game,
            "Which keys open and close this menu",
            &["F1 only", "Insert or F1", "Insert, F1 or Esc", "F12 only"],
            &[],
        ),
        "menu.pad_button" => ui(
            Audience::Player,
            "Controls",
            140,
            &["desktop"],
            Scope::Game,
            "Which controller button opens and closes this menu",
            &["Home", "None", "Back left", "Back right"],
            &[],
        ),
        "menu.launch" => ui(Audience::Debug, "", 0, &[], Scope::Game, "", &[], &[]),
        "menu.script" => ui(Audience::Debug, "", 0, &[], Scope::Game, "", &[], &[]),
        "control.socket" => ui(Audience::Debug, "", 0, &[], Scope::Game, "", &[], &[]),
        "present.capture" => ui(Audience::Debug, "", 0, &[], Scope::Game, "", &[], &[]),
        "video" => ui(Audience::Debug, "", 0, &[], Scope::Game, "", &[], &[]),
        "language" => switch(ui(
            Audience::Player,
            "Console",
            30,
            &["desktop"],
            Scope::Game,
            "The language of the game's name in the window title",
            &[],
            &[],
        )),
        "video.present_mode" => SettingUi {
            section: "Motion and timing".into(),
            ..ui(
                Audience::Player,
                "Graphics",
                20,
                &[],
                Scope::Game,
                "How a finished picture reaches the screen",
                &[
                    "Automatic",
                    "On",
                    "Adaptive",
                    "On, lowest delay",
                    "Fast, no tearing",
                    "Off",
                ],
                &[
                    "On, or the fastest way without tearing on a second screen",
                    "Wait for the screen to refresh, no tearing",
                    "A late picture shows at once. May tear without variable refresh",
                    "Wait for the refresh, but skip pictures a newer one has passed",
                    "The newest picture at each refresh, where the screen has it",
                    "Show every picture at once. May tear",
                ],
            )
        },
        "video.fullscreen_display" => ui(
            Audience::Player,
            "Graphics",
            31,
            &["desktop"],
            Scope::Game,
            "Chooses which screen to use in fullscreen",
            &[],
            &[],
        ),
        "video.fullscreen" => SettingUi {
            section: "Display and rendering".into(),
            ..ui(
                Audience::Player,
                "Graphics",
                30,
                &["desktop"],
                Scope::Game,
                "Lets supported screens match the game's frame rate",
                &[],
                &[],
            )
        },
        "video.gpu_driver" => SettingUi {
            section: "Display and rendering".into(),
            ..ui(
                Audience::Player,
                "Graphics",
                30,
                &["android"],
                Scope::Game,
                "Uses the device's built-in graphics driver or one you added",
                &[],
                &[],
            )
        },
        "gpu.math" => switch(ui(
            Audience::Player,
            "Graphics",
            40,
            &[],
            Scope::Game,
            "Trades a closer match to the original picture for speed",
            &["Exact", "Fast"],
            &[
                "The same picture as the console",
                "Faster on most GPUs. The picture may differ slightly from the console's",
            ],
        )),
        "video.frame_generation_method" => ui(
            Audience::Player,
            "Graphics",
            3,
            &[],
            Scope::Game,
            "Chooses how extra frames are made",
            &[
                "Auto",
                "FSR 3 Frame Generation",
                "DLSS Frame Generation",
                "Snapdragon frame extrapolation",
                "FSR 4 Frame Generation",
            ],
            &[
                "Uses motion from the game to fill gaps between frames",
                "Uses motion from the game to draw frames between existing ones",
                "Uses NVIDIA hardware to draw extra frames",
                "Predicts the next frame on a Snapdragon GPU",
                "Uses motion from the game to draw frames between existing ones",
            ],
        ),
        "video.anisotropy" => ui(
            Audience::Player,
            "Graphics",
            47,
            &[],
            Scope::Game,
            "Keeps surfaces clearer when viewed at an angle",
            &["Game default", "2x", "4x", "8x", "16x"],
            &[
                "Leaves angled surfaces as the game draws them",
                "Sharpens slightly angled surfaces",
                "Keeps more detail on sloping surfaces",
                "Keeps distant floors and roads clearer",
                "Keeps the most detail at steep viewing angles",
            ],
        ),
        "picture.sharpening" => ui(
            Audience::Player,
            "Graphics",
            10,
            &[],
            Scope::Game,
            "Sharpen the final picture independently of the upscaler",
            &["Off", "AMD CAS", "AMD RCAS"],
            &[
                "Leaves the picture as it is",
                "Makes fine details stand out",
                "Sharpens edges while limiting noise",
            ],
        ),
        "picture.sharpness" => SettingUi {
            locked_when: "picture.sharpening=off".into(),
            locked_note: "Choose a sharpening method first.".into(),
            ..ui(
                Audience::Player,
                "Graphics",
                11,
                &[],
                Scope::Game,
                "Sets how much sharpening to add to the finished picture",
                &[],
                &[],
            )
        },
        "picture.hdr" => ui(
            Audience::Player,
            "Picture",
            70,
            &[],
            Scope::Game,
            "Expand SDR highlights on HDR10 displays. Unsupported displays stay in SDR",
            &["Off", "HDR10"],
            &[],
        ),
        "picture.hdr_peak" => ui(
            Audience::Player,
            "Picture",
            71,
            &[],
            Scope::Game,
            "Peak display brightness in nits",
            &[],
            &[],
        ),
        "picture.hdr_paper_white" => ui(
            Audience::Player,
            "Picture",
            72,
            &[],
            Scope::Game,
            "Brightness of diffuse white in nits",
            &[],
            &[],
        ),
        "picture.upscale_quality" => ui(
            Audience::Player,
            "Graphics",
            12,
            &[],
            Scope::Game,
            "Sets the size the game draws before enlarging the picture",
            &[
                "Game default",
                "Native (100%)",
                "Quality (67%)",
                "Balanced (58%)",
                "Performance (50%)",
                "Ultra performance (33%)",
            ],
            &[
                "Uses the size the game requests",
                "Draws at full resolution before smoothing edges",
                "Draws at two thirds of the output width and height",
                "Balances fine detail and GPU work",
                "Draws at half the output width and height",
                "Draws at a third of the output width and height",
            ],
        ),
        "picture.dlss_model" => ui(
            Audience::Player,
            "Graphics",
            13,
            &["desktop"],
            Scope::Game,
            "Choose a model or a specific preset when using DLSS",
            &[
                "Automatic",
                "Transformer K",
                "Transformer M",
                "Transformer L",
                "Library default",
                "CNN E",
                "CNN F",
                "Transformer J",
                "Transformer by quality",
                "CNN (less memory)",
            ],
            &[
                "Picks a model based on available GPU memory",
                "Uses the K transformer model",
                "Uses the M transformer model",
                "Uses the L transformer model",
                "Lets the NVIDIA driver choose a model",
                "Uses the E model for lower memory use",
                "Uses the F convolutional model",
                "Uses the J transformer model",
                "Chooses a transformer preset based on quality",
                "Uses a convolutional model to save memory",
            ],
        ),
        "picture.upscaler" => ui(
            Audience::Player,
            "Graphics",
            1,
            &[],
            Scope::Game,
            "Makes the game's picture bigger and sharper",
            &[
                "Automatic",
                "The game's own",
                "Off",
                "Nearest neighbor",
                "Bilinear",
                "Sharp bilinear",
                "Lanczos",
                "AMD FSR 1 (EASU + RCAS)",
                "AMD FSR 2",
                "AMD FSR 3",
                "relift TAA",
                "NVIDIA DLSS",
                "AMD FSR 4",
                "Intel XeSS",
                "NVIDIA Image Scaling",
                "Snapdragon GSR 1",
                "Snapdragon GSR 2",
                "Arm ASR",
                "Apple MetalFX Spatial",
                "Apple MetalFX Temporal",
                "SMAA T2x",
            ],
            &[
                "Picks a method the game and GPU support",
                "Uses the game's original scaling",
                "Leaves the picture at the size the game draws",
                "Keeps hard pixel edges, even at uneven sizes",
                "Blends nearby pixels for a softer picture",
                "Blends only where enlarged pixels meet",
                "Preserves fine lines but can add halos",
                "Finds and sharpens edges in a single picture",
                "Combines recent frames to reduce shimmer",
                "Uses motion and earlier frames to sharpen moving detail",
                "Blends recent frames to steady edges with less GPU work",
                "Uses AI and motion to rebuild detail",
                "Needs AMD's library beside the program; runs FSR 2 without it",
                "Needs Intel's library beside the program; runs FSR 2 without it",
                "Enlarges the picture quickly up to twice its size. Uses Lanczos for larger sizes",
                "Quick, for any GPU. Sharpens edges while it enlarges",
                "Snapdragon Game Super Resolution 2 uses motion and depth",
                "Uses depth and motion from the game to restore detail",
                "Enlarges each picture on supported Apple devices",
                "Uses earlier frames to restore detail on supported Apple devices",
                "Blends edges from two frames to reduce shimmer",
            ],
        ),
        "picture.upscale_scale" => SettingUi {
            number_format: "0x".into(),
            ..ui(
                Audience::Player,
                "Graphics",
                8,
                &[],
                Scope::Game,
                "Sets how much to enlarge the picture. Zero fits it to the window",
                &[],
                &[],
            )
        },
        "picture.taa_sharpness" => ui(
            Audience::Player,
            "Graphics",
            5,
            &[],
            Scope::Game,
            "Sharpens the picture after relift TAA. Zero turns sharpening off",
            &[],
            &[],
        ),
        "picture.aa" => ui(
            Audience::Player,
            "Graphics",
            2,
            &[],
            Scope::Game,
            "Smooths jagged edges",
            &[
                "Off",
                "FXAA 3.11",
                "SMAA 1x",
                "Intel CMAA2",
                "relift TAA",
                "NVIDIA DLAA",
                "AMD FSR 2 Native AA",
                "AMD FSR 3 Native AA",
                "Forced MSAA 2x",
                "Forced MSAA 4x",
                "Forced MSAA 8x",
                "SMAA T2x",
                "Supersampling 1.5x",
                "Supersampling 2x",
                "Supersampling 4x",
            ],
            &[
                "Skips extra smoothing of jagged edges",
                "Quickly softens jagged edges",
                "Smooths jagged edges while keeping fine lines clear",
                "Smooths edges without blurring fine detail",
                "Smooths edges using recent frames without enlarging the picture",
                "Smooths edges with DLSS without enlarging the picture",
                "Smooths edges with FSR 2 without enlarging the picture",
                "Smooths edges with FSR 3 without enlarging the picture",
                "Smooths edges in supported GameCube games. Takes effect after restart",
                "Smooths more edges in supported GameCube games. Takes effect after restart",
                "Smooths the most edges in supported GameCube games. Takes effect after restart",
                "Blends edges from two frames to reduce shimmer",
                "Draws parts of the 3D picture at 1.5 times the size, then shrinks them to smooth edges",
                "Draws parts of the 3D picture at twice the size, then shrinks them to smooth edges",
                "Draws parts of the 3D picture at four times the size, then shrinks them to smooth edges",
            ],
        ),
        "picture.colour_vision" => ui(
            Audience::Player,
            "Picture",
            55,
            &[],
            Scope::Game,
            "Recolors the picture for color vision deficiency",
            &[
                "Off",
                "Protan (red-green)",
                "Deutan (red-green)",
                "Tritan (blue-yellow)",
            ],
            &[],
        ),
        "overlay.fps" => ui(
            Audience::Player,
            "Picture",
            90,
            &[],
            Scope::Game,
            "Show frame rate or frame times",
            &["Off", "Rate", "Rate and frame time", "Graph and parts"],
            &[
                "No counter",
                "The frames per second",
                "Adds the frame time and its slowest 1%",
                "Adds the last four seconds of frame times and where the time goes",
            ],
        ),
        "overlay.fps_corner" => ui(
            Audience::Player,
            "Picture",
            91,
            &[],
            Scope::Game,
            "Where the FPS counter sits",
            &["Top right", "Top left", "Bottom right", "Bottom left"],
            &[],
        ),
        "overlay.fps_resolution" => ui(
            Audience::Player,
            "Picture",
            92,
            &[],
            Scope::Game,
            "Adds the 3D size and the upscaler to the counter",
            &[],
            &[],
        ),
        "picture.grade" => ui(
            Audience::Player,
            "Picture",
            57,
            &[],
            Scope::Game,
            "Adjust the picture's tones",
            &["Off", "Warm", "Cool"],
            &[],
        ),
        "picture.aa_quality" => SettingUi {
            locked_when: "picture.aa!=smaa".into(),
            locked_note: "Choose SMAA 1x under Anti-aliasing first.".into(),
            ..ui(
                Audience::Player,
                "Graphics",
                6,
                &[],
                Scope::Game,
                "Higher quality smooths more edges but can slow the game down",
                &["Low", "Medium", "High", "Ultra"],
                &[
                    "Smooths short edges with the least GPU work",
                    "Looks farther along edges to smooth longer lines",
                    "Finds long and diagonal edges",
                    "Searches the farthest for long and diagonal edges",
                ],
            )
        },
        "picture.filter" => ui(
            Audience::Player,
            "Graphics",
            4,
            &[],
            Scope::Game,
            "How the picture fills the window",
            &[
                "Automatic",
                "Integer scaling",
                "Nearest neighbor",
                "Sharp bilinear",
            ],
            &[
                "Keeps the picture's shape and stays sharp at whole-number sizes",
                "Keeps pixels evenly sized and adds borders if needed",
                "Fills the window without blurring, but some pixels may be wider",
                "Fills the window by blending the edges of enlarged pixels",
            ],
        ),
        "renderdoc.capture" => ui(Audience::Debug, "", 0, &[], Scope::Game, "", &[], &[]),
        "renderdoc.capture_dir" => ui(Audience::Debug, "", 0, &[], Scope::Game, "", &[], &[]),
        "text_entry.text" => ui(Audience::Debug, "", 0, &[], Scope::Game, "", &[], &[]),
        "text_entry.default" => ui(Audience::Debug, "", 0, &[], Scope::Game, "", &[], &[]),
        "text_entry.panel" => ui(
            Audience::Debug,
            "",
            0,
            &[],
            Scope::Game,
            "When the panel for typing text shows",
            &["Automatic", "Always", "Never"],
            &[],
        ),
        "video.present_trace" => ui(Audience::Debug, "", 0, &[], Scope::Game, "", &[], &[]),
        "save.dir" => ui(
            Audience::Player,
            "Storage",
            10,
            &["desktop"],
            Scope::Game,
            "Where this game keeps its saves",
            &[],
            &[],
        ),
        "rtc.time" | "save.type" | "console.mode" | "dsi.sd" | "dsi.nand" | "dsi.microphone" => {
            ui(Audience::Debug, "", 0, &[], Scope::Game, "", &[], &[])
        }
        "vk.device" => ui(
            Audience::Player,
            "Graphics",
            50,
            &["desktop"],
            Scope::Device,
            "Chooses which graphics card games use",
            &[],
            &[],
        ),
        "stats.every" => ui(Audience::Debug, "", 0, &[], Scope::Game, "", &[], &[]),
        "stats.trace" => ui(Audience::Debug, "", 0, &[], Scope::Game, "", &[], &[]),
        "input.joycon_mouse" | "input.joycon_mouse_speed" => {
            ui(Audience::Debug, "", 0, &[], Scope::Game, "", &[], &[])
        }
        "vi.follow_display" => ui(
            Audience::Player,
            "Graphics",
            60,
            &[],
            Scope::Game,
            "Keeps motion smooth by matching the game to the screen",
            &[],
            &[],
        ),
        "vk.keep_attachments" => ui(
            Audience::Debug,
            "",
            0,
            &[],
            Scope::Game,
            "",
            &["Automatic", "On", "Off"],
            &[],
        ),
        "vk.decode_bc" => ui(
            Audience::Debug,
            "",
            0,
            &[],
            Scope::Game,
            "",
            &["Automatic", "On", "Off"],
            &[],
        ),
        "nvn.memory" => ui(
            Audience::Debug,
            "",
            0,
            &[],
            Scope::Game,
            "",
            &["Automatic", "Shared", "Copied", "Placed"],
            &[],
        ),
        "kernel.layout" => ui(
            Audience::Debug,
            "",
            0,
            &[],
            Scope::Game,
            "",
            &["Compact", "As on the console"],
            &[],
        ),
        "dsi.camera_image" | "clock.fixed_step" => {
            ui(Audience::Debug, "", 0, &[], Scope::Game, "", &[], &[])
        }
        "net.mode" => ui(
            Audience::Player,
            "Network",
            10,
            &[],
            Scope::Game,
            "Play with others nearby over your network",
            &["Off", "Over your network"],
            &[
                "The game finds no one nearby",
                "Other relift games and consoles with ldn_mitm on the same network can join",
            ],
        ),
        "net.interface" => ui(
            Audience::Player,
            "Network",
            20,
            &["desktop"],
            Scope::Game,
            "Empty picks the first network that works",
            &[],
            &[],
        ),
        "cpu.placement" | "cpu.pac" => ui(Audience::Debug, "", 0, &[], Scope::Game, "", &[], &[]),
        "cpu.pac_seed" => ui(Audience::Debug, "", 0, &[], Scope::Game, "", &[], &[]),
        "input.touch_pad.show" => ui(
            Audience::Player,
            "On-screen controller",
            10,
            &[],
            Scope::Game,
            "Automatic shows it only while no controller is connected",
            &["Automatic", "Always", "Never"],
            &[],
        ),
        "input.touch_pad.opacity" => ui(
            Audience::Player,
            "On-screen controller",
            20,
            &[],
            Scope::Game,
            "",
            &[],
            &[],
        ),
        "input.touch_pad.size" => ui(
            Audience::Player,
            "On-screen controller",
            30,
            &[],
            Scope::Game,
            "",
            &[],
            &[],
        ),
        "input.touch_pad.haptics" => ui(
            Audience::Player,
            "On-screen controller",
            40,
            &["android", "ios"],
            Scope::Game,
            "",
            &[],
            &[],
        ),
        "video.nds_layout" => ui(
            Audience::Player,
            "Screens",
            10,
            &[],
            Scope::Game,
            "How the two screens share the window",
            &[
                "Automatic",
                "Stacked",
                "Side by side",
                "Large top",
                "Large bottom",
                "Top only",
                "Bottom only",
            ],
            &[],
        ),
        "video.nds_displays" => ui(
            Audience::Player,
            "Screens",
            20,
            &[],
            Scope::Game,
            "What each display shows when there are two",
            &[
                "Automatic",
                "Swapped",
                "Top on both",
                "Bottom on both",
                "One display",
            ],
            &[],
        ),
        "video.nds_integer_scale" => ui(
            Audience::Player,
            "Screens",
            30,
            &[],
            Scope::Game,
            "Every pixel keeps its size",
            &[],
            &[],
        ),
        "video.nds_lcd_response" => ui(
            Audience::Player,
            "Screens",
            40,
            &[],
            Scope::Game,
            "Steady flicker effects, the way the console's slow screen shows them",
            &[],
            &[],
        ),
        "video.gb_color_correction" => ui(
            Audience::Player,
            "Picture",
            10,
            &[],
            Scope::Game,
            "The colors as the console's screen shows them",
            &[],
            &[],
        ),
        "video.vectrex_style" => ui(
            Audience::Player,
            "Picture",
            10,
            &[],
            Scope::Game,
            "How the lines of the picture look",
            &["Sharp", "Glow", "Phosphor"],
            &[
                "Thin lines, as bright as the beam was",
                "Sharp lines with a soft halo; dots and corners where the beam lingers shine more",
                "Glow, and lines fade after the beam has passed",
            ],
        ),
        "n64.picture.mode" => ui(
            Audience::Debug,
            "",
            0,
            &[],
            Scope::Game,
            "",
            &["Console", "Custom"],
            &[],
        ),
        "n64.picture.upscale" => ui(
            Audience::Player,
            "Picture",
            20,
            &[],
            Scope::Game,
            "Draws the 3D at a multiple of the console's resolution",
            &["Original", "2x", "4x", "8x", "Fit the screen"],
            &[],
        ),
        "n64.picture.downscale_steps" => ui(Audience::Debug, "", 0, &[], Scope::Game, "", &[], &[]),
        "n64.picture.crop_overscan" => {
            ui(Audience::Advanced, "", 0, &[], Scope::Game, "", &[], &[])
        }
        "n64.picture.deinterlace" => ui(
            Audience::Debug,
            "",
            0,
            &[],
            Scope::Game,
            "",
            &["Bob", "Weave"],
            &[],
        ),
        "video.frame_pacing" => ui(
            Audience::Player,
            "Graphics",
            22,
            &["desktop"],
            Scope::Game,
            "When each frame is shown",
            &[],
            &[],
        ),
        "video.save_pipeline_list" => ui(
            Audience::Player,
            "Graphics",
            52,
            &["desktop"],
            Scope::Game,
            "Save the pipelines your play built, to share",
            &[],
            &[],
        ),
        "app.restart" => ui(
            Audience::Player,
            "Console",
            900,
            &["desktop"],
            Scope::Game,
            "Starts the game again. Save your progress first",
            &[],
            &[],
        ),
        "app.quit" => ui(
            Audience::Player,
            "Console",
            910,
            &["desktop"],
            Scope::Game,
            "Ends the game. Save your progress first",
            &[],
            &[],
        ),
        "video.weak_laptop" => ui(
            Audience::Player,
            "Graphics",
            51,
            &["desktop"],
            Scope::Game,
            "The lightest settings at once",
            &[],
            &[],
        ),
        "video.frame_cap" => ui(
            Audience::Debug,
            "",
            0,
            &[],
            Scope::Game,
            "Raise it only with a mod made for a faster rate",
            &[],
            &[],
        ),
        "gpu.clock_floor" => ui(
            Audience::Player,
            "Graphics",
            47,
            &["android"],
            Scope::Game,
            "Keeps the GPU from slowing down mid-game",
            &[],
            &[],
        ),
        "display.second_screen_black" => ui(
            Audience::Player,
            "Graphics",
            49,
            &["android"],
            Scope::Game,
            "Covers a supported spare display with black",
            &[],
            &[],
        ),
        "gpu.clock_hold" => ui(
            Audience::Advanced,
            "Graphics",
            48,
            &["desktop"],
            Scope::Game,
            "Keeps an AMD GPU's clock up",
            &["Auto", "Off", "Peak", "Standard"],
            &[],
        ),
        "gpu.compress_textures" => ui(
            Audience::Advanced,
            "Graphics",
            49,
            &["desktop"],
            Scope::Game,
            "Uses a quarter of the video memory for big textures, at a small cost in sharpness",
            &[],
            &[],
        ),
        "video.low_latency" => ui(
            Audience::Player,
            "Graphics",
            23,
            &["desktop"],
            Scope::Game,
            "Shortens the time from your input to the picture",
            &[],
            &[],
        ),
        "picture.upscale_lod_bias" => ui(
            Audience::Player,
            "Graphics",
            9,
            &[],
            Scope::Game,
            "Keeps textures sharp when the game draws smaller",
            &[],
            &[],
        ),
        "video.auto_resolution" => ui(
            Audience::Player,
            "Graphics",
            46,
            &[],
            Scope::Game,
            "Adjusts picture detail to keep the game running smoothly",
            &[],
            &[],
        ),
        "video.render_resolution" => ui(
            Audience::Player,
            "Graphics",
            46,
            &[],
            Scope::Game,
            "How sharp the game draws its picture",
            &[],
            &[],
        ),
        "gpu.profile"
        | "profile"
        | "gpu.profile_memory"
        | "gpu.breadcrumbs"
        | "present.flash"
        | "debug.gdb"
        | "debug.trace_fn"
        | "debug.gdb_wait"
        | "debug.snapshot"
        | "debug.check_marks"
        | "debug.hang_after"
        | "debug.input_record"
        | "debug.menu_shots"
        | "debug.headless_size" => ui(Audience::Debug, "", 0, &[], Scope::Game, "", &[], &[]),
        "user.name" => ui(
            Audience::Player,
            "Console",
            20,
            &[],
            Scope::Game,
            "The name the game shows for you, also to other players",
            &[],
            &[],
        ),
        "input.mouse.mode" => ui(
            Audience::Player,
            "Controls",
            50,
            &[],
            Scope::Game,
            "What moving the mouse does in the game",
            &["Off", "As the right stick", "Turns the camera"],
            &[],
        ),
        "input.mouse.sensitivity" => ui(
            Audience::Player,
            "Controls",
            60,
            &[],
            Scope::Game,
            "How far the mouse turns the camera",
            &[],
            &[],
        ),
        "input.mouse.invert_x" => ui(
            Audience::Player,
            "Controls",
            70,
            &[],
            Scope::Game,
            "",
            &[],
            &[],
        ),
        "input.mouse.invert_y" => ui(
            Audience::Player,
            "Controls",
            80,
            &[],
            Scope::Game,
            "",
            &[],
            &[],
        ),
        "input.mouse.capture" => ui(
            Audience::Player,
            "Controls",
            90,
            &["desktop"],
            Scope::Game,
            "A click hides and holds the mouse. Escape lets it go",
            &[],
            &[],
        ),
        "input.left_stick_dead_zone" => ui(
            Audience::Player,
            "Controls",
            110,
            &[],
            Scope::Game,
            "Raise it if the left stick drifts",
            &[],
            &[],
        ),
        "input.right_stick_dead_zone" => ui(
            Audience::Player,
            "Controls",
            111,
            &[],
            Scope::Game,
            "Raise it if the right stick drifts",
            &[],
            &[],
        ),
        "input.measure_dead_zones" => ui(
            Audience::Player,
            "Controls",
            112,
            &[],
            Scope::Game,
            "Move both sticks around, then let go",
            &[],
            &[],
        ),
        "input.pad_background" => ui(
            Audience::Player,
            "Controls",
            120,
            &["desktop"],
            Scope::Game,
            "Controllers play the game behind other windows",
            &[],
            &[],
        ),
        "input.menu" => ui(Audience::Debug, "", 0, &[], Scope::Device, "", &[], &[]),
        "input.prompts" => ui(
            Audience::Player,
            "Controls",
            100,
            &[],
            Scope::Game,
            "Which controller's buttons the game shows",
            &[
                "Automatic",
                "Keyboard",
                "Xbox",
                "PlayStation 4",
                "PlayStation 5",
                "Nintendo Switch",
                "Steam",
            ],
            &[],
        ),
        _ => SettingUi::default(),
    }
}

/// The settings the runtime defines, as the self-description lists them.
/// A test keeps this list equal to the declarations in `runtime/`.
#[must_use]
pub fn runtime_settings() -> Vec<Setting> {
    let s = |key: &str, label: &str, description: &str, default: Value, kind| Setting {
        key: key.into(),
        label: label.into(),
        description: description.into(),
        apply: Apply::Start,
        default,
        kind,
        ui: runtime_ui(key),
    };
    let mut v = vec![
        s(
            "cpu.placement",
            "CPU role placement",
            "Off keeps the normal render-core reservation. Affinity moves guest, replay and present threads to the faster allowed CPUs on Linux and Android; uclamp asks the scheduler for a utilization floor. Hint enables Android performance hints; all requests all available arms.",
            Value::String("off".into()),
            SettingKind::Enum {
                choices: ["off", "affinity", "uclamp", "hint", "all"]
                    .map(String::from)
                    .into(),
            },
        ),
        s(
            "menu.shortcut",
            "Menu shortcut",
            "Which keys open and close relift's menu while the game runs: F1; Insert too, and Esc too as a PC game's pause menu (while the menu is open Esc still goes back a page or closes it); or F12 alone, the default of a computer whose own keyboard has F1, Insert and Esc",
            Value::String("f1".into()),
            SettingKind::Enum {
                choices: ["f1", "f1_insert", "f1_insert_escape", "f12"]
                    .map(String::from)
                    .into(),
            },
        ),
        s(
            "menu.pad_button",
            "Controller menu button",
            "Which of the controller's buttons opens and closes relift's menu, so that no keyboard is needed: Home, or one of the back buttons of a pad that has them; none leaves all of them to the game",
            Value::String("home".into()),
            SettingKind::Enum {
                choices: ["home", "none", "paddle_left", "paddle_right"]
                    .map(String::from)
                    .into(),
            },
        ),
        s(
            "menu.launch",
            "Open the settings screen first",
            "Opens the settings screen as the window opens, before the game shows anything, with Start game to go on: the game icon's Settings entry on a desktop and the Game settings shortcut on Android start the program with it. A next-start setting changed there starts the program again",
            Value::Bool(false),
            SettingKind::Bool,
        ),
        s(
            "menu.script",
            "Settings screen script",
            "Drives the window's settings screen by time, for tests and screenshots: comma separated <ms>:<step> after the window opens, steps open (the pause sheet), settings, f1, f2, f11, up, down, left, right, accept, back, next, prev, page=<title>, dark, light, quit and shot=<file.png> (what the window shows). Empty: off",
            Value::String(String::new()),
            SettingKind::String,
        ),
        s(
            "control.socket",
            "Control socket",
            "Starts the control bridge: a local socket (a Unix socket on Linux, macOS and Android; a pipe name on Windows) that a tool reads the game's published values from, as newline-delimited JSON (docs/reference/control.md). The folder must be yours and closed to others. Empty: off",
            Value::String(String::new()),
            SettingKind::String,
        ),
        s(
            "video.frame_limit",
            "Frame limit",
            "The most pictures a second the game hands the window: off, 30, 60 or 120. The game waits for its turn when it would hand more, so a fast guest does not run ahead of the limit",
            Value::String("60".into()),
            SettingKind::Enum {
                choices: ["off", "30", "60", "120"].map(String::from).into(),
            },
        ),
        s(
            "video.frame_generation",
            "Frame multiplier",
            "Frames the window shows between two of the game's own, made from the depth and motion the game's frame handed relift's upscaler (its motion vectors, or the camera's motion from depth): off; auto or 2x, a frame made half-way between each two of the game's (AMD FidelityFX Frame Interpolation). The game's own frames are shown unchanged and the game keeps its own rate; frames without motion (menus, movies, loading screens, games without an upscaler) get no made frames",
            Value::String("off".into()),
            SettingKind::Enum {
                choices: ["off", "auto", "2x"].map(String::from).into(),
            },
        ),
        s(
            "video.window_size",
            "Window size",
            "The size the game's window opens at on a desktop, in screen points; auto is the size the game asks for. A window the player resizes keeps its new size until the next start",
            Value::String("auto".into()),
            SettingKind::Enum {
                choices: ["auto", "1280x720", "1600x900", "1920x1080", "2560x1440"]
                    .map(String::from)
                    .into(),
            },
        ),
        s(
            "audio.volume",
            "Volume",
            "This game's volume in percent, applied to its sound before the host's own volume",
            Value::from(100),
            SettingKind::Int {
                min: 0,
                max: 100,
                step: 1,
            },
        ),
        s(
            "audio.output",
            "Output",
            "The name of the sound device the game plays on; empty is the system's default device, which follows the system when it changes",
            Value::String(String::new()),
            SettingKind::String,
        ),
        s(
            "audio.mute_background",
            "Mute in the background",
            "Silences the game while another window has the focus",
            Value::Bool(true),
            SettingKind::Bool,
        ),
        Setting {
            apply: Apply::Live,
            ..s(
                "audio.pad_volume",
                "Controller speaker volume",
                "How loud the controller's own speaker plays the sounds a game sends it, in percent of the sound's level; 0 turns the speaker off",
                Value::from(100),
                SettingKind::Int {
                    min: 0,
                    max: 200,
                    step: 5,
                },
            )
        },
        Setting {
            apply: Apply::Live,
            ..s(
                "audio.pad_sync",
                "Controller sync",
                "Lines up the sounds that play on both the controller and the game's output, in milliseconds: above 0 the controller waits, below 0 the game's output waits",
                Value::from(0),
                SettingKind::Int {
                    min: -200,
                    max: 200,
                    step: 5,
                },
            )
        },
        s(
            "audio.pad_output",
            "Controller sound device",
            "Part of the name of the sound device of the controller that plays the game's sounds and HD haptics; empty is the first controller whose sound card the host finds",
            Value::String(String::new()),
            SettingKind::String,
        ),
        s(
            "audio.source_trace",
            "Sound class trace",
            "Logs each sound a voice starts that a game classes for the controller's speaker, with its id and class, to check the game's classes",
            Value::Bool(false),
            SettingKind::Bool,
        ),
        Setting {
            apply: Apply::Live,
            ..s(
                "input.rumble_strength",
                "Vibration strength",
                "Scales the game's vibration on every controller, in percent",
                Value::from(100),
                SettingKind::Int {
                    min: 25,
                    max: 200,
                    step: 5,
                },
            )
        },
        s(
            "video",
            "Window backend",
            "auto opens SDL3 when it is built in and a display exists; sdl3 skips the display check; headless (or none) opens no window; offscreen opens one window without a display (a headless Vulkan surface), so the presenter and its pacing run in headless runs and tests",
            Value::String("auto".into()),
            SettingKind::Enum {
                choices: ["auto", "sdl3", "headless", "none", "offscreen"]
                    .map(String::from)
                    .into(),
            },
        ),
        s(
            "language",
            "Game name language",
            "The language of the game's window title: a language name such as AmericanEnglish or French, or a locale such as ja or fr_CA. Empty follows the host's language",
            Value::String(String::new()),
            SettingKind::String,
        ),
        s(
            "video.present_mode",
            "Vertical sync",
            "How the host shows a finished frame. auto: fifo for the game's own window, mailbox where the surface has it for windows on other displays. fifo: at the display's next refresh. relaxed: at once when the frame is late (a variable refresh display shows it as it arrives; a fixed one may tear). latest_ready: fifo that drops queued frames a newer one has passed. mailbox: the newest frame at each refresh. immediate: at once, may tear. A mode the surface lacks falls back to auto",
            Value::String("auto".into()),
            SettingKind::Enum {
                choices: [
                    "auto",
                    "fifo",
                    "relaxed",
                    "latest_ready",
                    "mailbox",
                    "immediate",
                ]
                .map(String::from)
                .into(),
            },
        ),
        s(
            "video.frame_cap",
            "Frame rate cap",
            "The rate, in frames a second, of the display a guest paces its frames to (its vsync timeline and swapchains, for a guest layer that has them). 60 is the console's and the default. A game made for 60 frames a second runs its game logic too fast at another rate: raise it only with a mod that makes the game follow the measured frame time",
            Value::from(60),
            SettingKind::Int {
                min: 20,
                max: 480,
                step: 0,
            },
        ),
        s(
            "video.frame_pacing",
            "Frame pacing",
            "When each frame is shown. Off: as soon as it is ready. On: at an even interval, the frames' average, for less stutter at up to one frame of delay",
            Value::Bool(false),
            SettingKind::Bool,
        ),
        s(
            "video.save_pipeline_list",
            "Save my pipeline list",
            "Helps remove first-load stutter for everyone: saves the pipelines your play built (their keys: shader hashes and draw state, no game data) with a report as a zip in Downloads, to send to the game's maintainers. Nothing is uploaded for you",
            Value::Null,
            SettingKind::Action {
                button: "Save".into(),
                opens: String::new(),
            },
        ),
        s(
            "app.restart",
            "Restart",
            "Starts the game again from the beginning, as closing and opening it would. Save your progress first. The settings screen asks for a second press before it restarts",
            Value::Null,
            SettingKind::Action {
                button: "Restart".into(),
                opens: String::new(),
            },
        ),
        s(
            "app.quit",
            "Quit",
            "Ends the game, as closing its window would. Save your progress first. The settings screen asks for a second press before it quits",
            Value::Null,
            SettingKind::Action {
                button: "Quit".into(),
                opens: String::new(),
            },
        ),
        s(
            "video.weak_laptop",
            "Set up for a weak laptop",
            "For integrated graphics: the game's smallest render size with its own upscaler, the plain window scale without sharpening, no edge smoothing, and handheld mode, which applies after a restart. Shown on integrated graphics only",
            Value::Null,
            SettingKind::Action {
                button: "Apply".into(),
                opens: String::new(),
            },
        ),
        s(
            "video.present_trace",
            "Present trace",
            "A file to write a line to for each frame the core presenter shows: when the guest handed the frame over, when it was queued to the display and when the display showed it (nanoseconds of the host clock), where the device can wait for presents. Empty: off",
            Value::String(String::new()),
            SettingKind::String,
        ),
        s(
            "video.fullscreen",
            "Fullscreen",
            "Open the game's window fullscreen. A compositor applies variable refresh (adaptive sync) only to fullscreen windows, so frames that miss the display's refresh show as soon as they are ready there. Off: a normal window",
            Value::Bool(false),
            SettingKind::Bool,
        ),
        s(
            "video.fullscreen_display",
            "Fullscreen monitor",
            "The display Fullscreen, F11 and Alt+Enter use, by its name; empty: the display the window is on",
            Value::String(String::new()),
            SettingKind::String,
        ),
        s(
            "video.gpu_driver",
            "GPU driver",
            "Android: system uses the device's Vulkan driver; the name of an installed driver package (a meta.json and its library under the app's gpu_drivers folder) loads that driver instead",
            Value::String("system".into()),
            SettingKind::String,
        ),
        s(
            "gpu.math",
            "Shader math",
            "exact gives the console GPU's float results bit for bit; native uses this GPU's own multiply-add, special functions and denormal handling, which is faster on GPUs that are not NVIDIA's and changes the picture from the console's. Games that translate shaders read the tables of the mode chosen",
            Value::String("exact".into()),
            SettingKind::Enum {
                choices: ["exact", "native"].map(String::from).into(),
            },
        ),
        s(
            "gpu.clock_floor",
            "Minimum GPU speed",
            "Android: keeps the GPU clock up while a frame's work runs, so the GPU does not clock down between frames and stretch the next one: steadier frame times, more battery. Through VK_QCOM_queue_perf_hint on Qualcomm's driver, else an ADPF performance hint session told each frame's work time against 60 frames a second. Other hosts: no effect",
            Value::Bool(true),
            SettingKind::Bool,
        ),
        s(
            "display.second_screen_black",
            "Black second screen",
            "Covers a supported spare Android display with black while the game is visible. A game using its own second screen takes precedence.",
            Value::Bool(false),
            SettingKind::Bool,
        ),
        s(
            "gpu.clock_hold",
            "GPU clock hold",
            "Linux with an AMD GPU: asks the driver for a stable power state while the game runs, so the GPU clock does not drop in the gaps between frames. auto holds the peak on a handheld's own APU while its power level is automatic; off leaves the driver's clocks; peak and standard hold that state on any AMD GPU, whatever its power level. It costs power. Other GPUs and hosts: no effect",
            Value::String("auto".into()),
            SettingKind::Enum {
                choices: ["auto", "off", "peak", "standard"].map(String::from).into(),
            },
        ),
        s(
            "gpu.compress_textures",
            "Compress large textures",
            "Keeps the game's large compressed textures (ASTC) at 8 bits a texel in the GPU's memory instead of 32, on a GPU that cannot sample them as they are (desktop NVIDIA and AMD): each is decoded, then re-encoded as BC3 on the GPU, a quarter of the memory. The encoding is lossy: textures look a little softer and blockier, so it is off unless the game runs out of video memory. A GPU that samples ASTC itself keeps every texture exact and ignores it. Takes effect for textures made after the change, at start",
            Value::Bool(false),
            SettingKind::Bool,
        ),
        s(
            "video.low_latency",
            "Low latency",
            "Marks each present for the GPU driver so it can pace the frame: NVIDIA Reflex (VK_NV_low_latency2) on NVIDIA, AMD Anti-Lag (VK_AMD_anti_lag) on AMD, where the driver has the extension; elsewhere no effect. It paces the presenter, so a game that runs far ahead of it gains less. At start",
            Value::Bool(false),
            SettingKind::Bool,
        ),
        s(
            "picture.upscale_lod_bias",
            "Texture detail",
            "When a temporal upscaler (FSR 2, FSR 3 or DLSS) is chosen and the game draws at a smaller size than the console, adds a texture detail bias to the samplers the game biases below zero, log2 of the share over the 3/4 the game was made for (DLSS one step finer), so the upscaler has the output's detail to work from. Games whose GPU layer makes the samplers, at start; takes effect for samplers made after the change",
            Value::Bool(true),
            SettingKind::Bool,
        ),
        s(
            "video.auto_resolution",
            "Auto render resolution",
            "Steps the render resolution one size at a time in the first minutes of play toward what this PC holds at its frame rate cap: smaller where frames are missed and the GPU is the cause, larger with room to spare. At most two steps, never up after down. Needs a game that offers sizes and a layer that reports its GPU time (a GPU layer with gpu.profile on)",
            Value::Bool(false),
            SettingKind::Bool,
        ),
        s(
            "video.render_resolution",
            "Render resolution",
            "The height in lines the game draws at. 0 keeps the console size. -1 (Match window) chooses the smallest offered size that covers the fitted 16:9 picture, up to the console size. It overrides automatic tuning, not display scaling. Games without a size list hide this setting.",
            Value::from(0),
            SettingKind::Int {
                min: -1,
                max: 4320,
                step: 0,
            },
        ),
        s(
            "gpu.profile",
            "GPU profile",
            "Times the GPU work of every batch with timestamps: render passes, dispatches, copies, clears, uploads and the layer's own work (the present copy, the upscaler), plus the time between batches and the presenter's own GPU work, and logs a ranking every 5 seconds. Each timestamp waits for the work before it, so the game runs slower while it is on. Off: no timestamps",
            Value::Bool(false),
            SettingKind::Bool,
        ),
        s(
            "gpu.breadcrumbs",
            "GPU breadcrumbs",
            "NVN guests: writes one marker into a host buffer after each draw and dispatch, so a lost or hung GPU's stop report names the draws it had started and not finished. auto turns it on for AMD GPUs, where the marker is native and costs about 80 ns a draw, and off elsewhere (an NVIDIA driver pays about 0.2 us a draw); on and off force it",
            Value::String("auto".into()),
            SettingKind::Enum {
                choices: ["auto", "on", "off"].map(String::from).into(),
            },
        ),
        s(
            "gpu.profile_memory",
            "GPU memory report",
            "With the GPU profile on, every report interval also logs which memory each timed pass and dispatch binds and uses (loads, stores, atomics), where that memory lives (host memory over the bus, a device mirror, device-local, placed), the GPU time split by it, the transfers and full-readback fallbacks, and per pool the GPU reads and writes against the CPU pages written. Needs gpu.profile; off: no accounting",
            Value::Bool(false),
            SettingKind::Bool,
        ),
        Setting {
            apply: Apply::Live,
            ..s(
                "video.frame_generation_method",
                "Frame generation",
                "Chooses how extra frames are made",
                Value::String("auto".into()),
                SettingKind::Enum {
                    choices: ["auto", "fsr3", "dlssg", "adreno", "fsr4"]
                        .map(String::from)
                        .into(),
                },
            )
        },
        s(
            "video.anisotropy",
            "Anisotropic filtering",
            "Keeps surfaces clearer when viewed at an angle",
            Value::String("0".into()),
            SettingKind::Enum {
                choices: ["0", "2", "4", "8", "16"].map(String::from).into(),
            },
        ),
        Setting {
            apply: Apply::Live,
            ..s(
                "picture.sharpening",
                "Sharpening",
                "Sharpen the final picture independently of the upscaler",
                Value::String("off".into()),
                SettingKind::Enum {
                    choices: ["off", "cas", "rcas"].map(String::from).into(),
                },
            )
        },
        Setting {
            apply: Apply::Live,
            ..s(
                "picture.sharpness",
                "Sharpening strength",
                "Sets how much sharpening to add to the finished picture",
                Value::from(50),
                SettingKind::Int {
                    min: 0,
                    max: 100,
                    step: 0,
                },
            )
        },
        s(
            "picture.hdr",
            "HDR output",
            "Expand SDR highlights on HDR10 displays. Unsupported displays stay in SDR",
            Value::String("off".into()),
            SettingKind::Enum {
                choices: ["off", "hdr10"].map(String::from).into(),
            },
        ),
        s(
            "picture.hdr_peak",
            "HDR peak brightness",
            "Peak display brightness in nits",
            Value::from(1000),
            SettingKind::Int {
                min: 400,
                max: 4000,
                step: 0,
            },
        ),
        s(
            "picture.hdr_paper_white",
            "HDR paper white",
            "Brightness of diffuse white in nits",
            Value::from(203),
            SettingKind::Int {
                min: 80,
                max: 400,
                step: 0,
            },
        ),
        Setting {
            apply: Apply::Live,
            ..s(
                "picture.aa",
                "Anti-aliasing",
                "FXAA 3.11, SMAA 1x and Intel CMAA2 smooth the final picture. TAA, NVIDIA DLAA and AMD FSR 2 or 3 Native AA replace in-frame upscaling and request native resolution. They need depth and motion from the game",
                Value::String("off".into()),
                SettingKind::Enum {
                    choices: [
                        "off", "fxaa", "smaa", "cmaa2", "taa", "dlaa", "fsr2", "fsr3", "msaa2x",
                        "msaa4x", "msaa8x", "smaa_t2x", "ssaa15", "ssaa2", "ssaa4",
                    ]
                    .map(String::from)
                    .into(),
                },
            )
        },
        Setting {
            apply: Apply::Live,
            ..s(
                "picture.colour_vision",
                "Color vision correction",
                "Recolors the picture the window shows for red-green (protan, deutan) or blue-yellow (tritan) color vision deficiency, keeping luminance and grays. Anything but off changes the picture from the console's",
                Value::String("off".into()),
                SettingKind::Enum {
                    choices: ["off", "protan", "deutan", "tritan"]
                        .map(String::from)
                        .into(),
                },
            )
        },
        Setting {
            apply: Apply::Live,
            ..s(
                "overlay.fps",
                "FPS counter",
                "A card in a corner of the window with the frame rate and, from the next levels, the frame time with its slowest 1%, the last four seconds of frame times and where the time goes. Drawn over the picture by the runtime, for every game; it is not in screenshots of the game",
                Value::String("off".into()),
                SettingKind::Enum {
                    choices: ["off", "rate", "time", "graph"].map(String::from).into(),
                },
            )
        },
        Setting {
            apply: Apply::Live,
            ..s(
                "overlay.fps_corner",
                "FPS counter corner",
                "The corner of the window the FPS counter's card sits in",
                Value::String("top_right".into()),
                SettingKind::Enum {
                    choices: ["top_right", "top_left", "bottom_right", "bottom_left"]
                        .map(String::from)
                        .into(),
                },
            )
        },
        Setting {
            apply: Apply::Live,
            ..s(
                "overlay.fps_resolution",
                "FPS counter resolution lines",
                "Adds the size the 3D is drawn at, what upscales it and the size it gives to the FPS counter's card, as the last frame drew them (for games whose layer reports them)",
                Value::Bool(false),
                SettingKind::Bool,
            )
        },
        Setting {
            apply: Apply::Live,
            ..s(
                "picture.grade",
                "Color grade",
                "A color grade over the picture the window shows: warm or cool tints (a game's own looks come from its mods). Anything but off changes the picture from the console's",
                Value::String("off".into()),
                SettingKind::Enum {
                    choices: ["off", "warm", "cool"].map(String::from).into(),
                },
            )
        },
        Setting {
            apply: Apply::Live,
            ..s(
                "picture.screen_shader",
                "ScreenFX preset",
                "Optional ScreenFX preset for the picture before overlays. Empty disables it; relift:<name> selects a bundled preset, otherwise use an absolute shader or preset path or a path under relift's screen-shaders data folder",
                Value::String(String::new()),
                SettingKind::String,
            )
        },
        Setting {
            apply: Apply::Live,
            ..s(
                "picture.screen_shader_strength",
                "Strength",
                "How much of the ScreenFX effect to blend with the original picture, as a percentage",
                Value::from(100),
                SettingKind::Int {
                    min: 0,
                    max: 100,
                    step: 5,
                },
            )
        },
        Setting {
            apply: Apply::Live,
            ..s(
                "picture.aa_quality",
                "SMAA quality",
                "SMAA's preset: higher finds longer and diagonal edges and costs more GPU time. With smaa on it changes the picture from the console's",
                Value::String("high".into()),
                SettingKind::Enum {
                    choices: ["low", "medium", "high", "ultra"].map(String::from).into(),
                },
            )
        },
        Setting {
            apply: Apply::Live,
            ..s(
                "picture.filter",
                "Screen fit",
                "How windows scale and sample the picture. default: fill the window with the picture's shape kept (bars only for what is left over), or whole multiples where a setting such as video.nds_integer_scale asks, nearest at whole multiples, sharp_bilinear above 2x when the scale is not whole, bilinear below 2x. integer: whole multiples only, sharp. nearest: fill the window, sharp uneven pixels. sharp_bilinear: fill the window with even pixels whose edges blend over one screen pixel. Anything but nearest sampling changes the picture from the console's",
                Value::String("default".into()),
                SettingKind::Enum {
                    choices: ["default", "integer", "nearest", "sharp_bilinear"]
                        .map(String::from)
                        .into(),
                },
            )
        },
        Setting {
            apply: Apply::Live,
            ..s(
                "picture.upscaler",
                "Upscaling",
                "Inside the frame, before the game's UI, auto uses the game's own upscaler if it can run. Otherwise, auto chooses by GPU: taa on integrated and mobile GPUs; fsr3 on discrete AMD GPUs, with fsr2 then taa as fallbacks; and on other discrete GPUs dlss where it runs, else fsr2 then taa. For Vulkan windows without an in-frame upscaler, auto uses fsr1 when the picture grows; game uses only the game's own; off copies the picture at its render size; nearest, bilinear, sharp_bilinear and lanczos are relift's; fsr1 is AMD FSR 1 (EASU and RCAS); fsr2 and fsr3 are AMD FSR 2 and the FSR 3 upscaler, temporal, where the game gives depth and motion vectors, else FSR 1; taa is relift's plain temporal upscaler, else bilinear; dlss is NVIDIA DLSS, temporal, on an NVIDIA GPU with the driver's NGX library and NVIDIA's DLSS library beside the program, else fsr2; fsr4 and xess are AMD's and Intel's libraries beside the program (relift ships neither), else fsr2; nis is NVIDIA Image Scaling, spatial, 1x to 2x (larger sizes use lanczos); sgsr is Qualcomm's Snapdragon Game Super Resolution 1, spatial. asr opts into Arm ASR Balanced with in-frame depth and motion on Vulkan GPUs with 16-bit shader support; falls back to FSR 2 without that support and uses FSR 1 without temporal inputs. Every choice but game changes the picture from the console's",
                Value::String("auto".into()),
                SettingKind::Enum {
                    choices: [
                        "auto",
                        "game",
                        "off",
                        "nearest",
                        "bilinear",
                        "sharp_bilinear",
                        "lanczos",
                        "fsr1",
                        "fsr2",
                        "fsr3",
                        "taa",
                        "dlss",
                        "fsr4",
                        "xess",
                        "nis",
                        "sgsr",
                        "sgsr2",
                        "asr",
                        "metalfx-spatial",
                        "metalfx-temporal",
                        "smaa_t2x",
                    ]
                    .map(String::from)
                    .into(),
                },
            )
        },
        Setting {
            apply: Apply::Live,
            ..s(
                "picture.upscale_quality",
                "Upscale quality",
                "The size a temporal upscaler (dlss, fsr2, fsr3, taa) has a game draw at, for games whose render size relift sets: game keeps the game's own; native draws at the output size (DLAA); quality 67%, balanced 58%, performance 50% and ultra_performance 33% of each side",
                Value::String("game".into()),
                SettingKind::Enum {
                    choices: [
                        "game",
                        "native",
                        "quality",
                        "balanced",
                        "performance",
                        "ultra_performance",
                    ]
                    .map(String::from)
                    .into(),
                },
            )
        },
        Setting {
            apply: Apply::Live,
            ..s(
                "picture.dlss_model",
                "DLSS model",
                "Automatic picks a model for the installed DLSS library, render size and video memory. Choose a letter to request the same preset at every size. The driver can override it",
                Value::String("auto".into()),
                SettingKind::Enum {
                    choices: [
                        "auto",
                        "k",
                        "m",
                        "l",
                        "default",
                        "e",
                        "f",
                        "j",
                        "transformer",
                        "cnn",
                    ]
                    .map(String::from)
                    .into(),
                },
            )
        },
        s(
            "profile",
            "Settings for this PC",
            "Measure this computer's GPU, its memory, CPU and RAM at start and use the defaults chosen for them (relift/hwprofile.h) wherever nothing else sets a setting. Off: relift's built-in defaults",
            Value::Bool(true),
            SettingKind::Bool,
        ),
        Setting {
            apply: Apply::Live,
            ..s(
                "picture.upscale_scale",
                "Upscale size",
                "For the window upscaler: by default or at 0, scale to the rectangle where the window shows the picture. A number above 0 sets a fixed multiple of the source size",
                Value::from(2),
                SettingKind::Int {
                    min: 0,
                    max: 8,
                    step: 0,
                },
            )
        },
        Setting {
            apply: Apply::Live,
            ..s(
                "picture.taa_sharpness",
                "TAA sharpening",
                "How strongly AMD's RCAS sharpens the picture the taa upscaler writes, from 0 (no sharpening pass) to 1 (its strongest). Anything but 0 changes the picture further from the console's",
                Value::from(0.5),
                SettingKind::Float {
                    min: 0.0,
                    max: 1.0,
                    step: 0.05,
                },
            )
        },
        s(
            "renderdoc.capture",
            "RenderDoc capture",
            "<present>[:<frames>]: when the program runs under RenderDoc, capture that many frames (default 1) from the numbered guest present (counting from 1), including runs with no window. file: capture the next present each time a file named capture-next appears in the capture folder (the program removes it). Only Vulkan work is captured. Empty: off",
            Value::String(String::new()),
            SettingKind::String,
        ),
        s(
            "renderdoc.capture_dir",
            "RenderDoc capture folder",
            "Where RenderDoc writes the captures renderdoc.capture asks for. Empty: the captures folder of the user data folder",
            Value::String(String::new()),
            SettingKind::String,
        ),
        s(
            "present.capture",
            "Window capture (debugging)",
            "Debugging: <folder>[:<every>][:<from>-<to>] writes the window's pictures exactly as they reach the screen, after relift's scaling, picture passes and overlays, as <folder>/present-<frame>-d<draw>.png (frame: the number of the guest frame handed to the window; draw: the number of the swapchain image drawn, counting from 1), every <every>th draw (default 1), only draws of the frames from <from> to before <to> when given, with a log line each saying what the presenter drew. Each capture waits for the GPU. Empty: off",
            Value::String(String::new()),
            SettingKind::String,
        ),
        s(
            "present.flash",
            "Flash watch (debugging)",
            "Debugging: <folder>[:<threshold>] reads back every new frame the window shows and, when one frame differs sharply from the frames on both sides while those two agree, writes the three as <folder>/flash-<frame>/present-<n>.png with flash.json (threshold in luminance steps, default 10). Each new frame waits for the GPU. Empty: off",
            Value::String(String::new()),
            SettingKind::String,
        ),
        s(
            "debug.gdb",
            "GDB server port",
            "A port on 127.0.0.1 where a GDB remote-protocol server waits for gdb or lldb, which then see the guest's threads, registers and memory by guest address. 0: off",
            Value::from(0),
            SettingKind::Int {
                min: 0,
                max: 65535,
                step: 0,
            },
        ),
        s(
            "debug.trace_fn",
            "Trace function calls (debugging)",
            "Debugging, in a development build: comma separated globs of the lifted functions whose entry is logged (`trace` lines with the function and the first three argument registers, then the return addresses of its caller and the caller's caller where the CPU keeps a frame chain). A glob is tried against the host symbol, the guest name, module+0x<offset> and fn_<8 hex digits> of the offset, so a stripped game's functions are named by address, as fn_008[0-3]* or tenpex+0x824e*. Empty: off",
            Value::String(String::new()),
            SettingKind::String,
        ),
        s(
            "debug.gdb_wait",
            "Wait for the debugger",
            "With debug.gdb set, the game starts only once a debugger attached and continued",
            Value::Bool(false),
            SettingKind::Bool,
        ),
        s(
            "debug.snapshot",
            "Diagnostic snapshot presents",
            "In a development build, F12, holding Minus while clicking the right stick, or a snapshot-now file in the save folder writes a snapshot folder (memory, GPU, batches, threads, the picture and the settings) covering that many presents after the trigger. 0: no trigger works",
            Value::from(3),
            SettingKind::Int {
                min: 0,
                max: 600,
                step: 0,
            },
        ),
        s(
            "debug.check_marks",
            "Check write marks (debugging)",
            "Debugging: pages a layer tracks by write marks are also write protected, as before marks, and a write that faults on one and leaves no mark by the next collection but one is logged as an unmarked write, with the host code that made it, once per site. Slower: every first write to such a page after each collection faults",
            Value::Bool(false),
            SettingKind::Bool,
        ),
        s(
            "debug.input_record",
            "Record input (debugging)",
            "Debugging: <file> records what every input control read each guest frame, from the first frame on, as an input script (<frame>+<frames>:<port>.<control>=<value> steps, programs' notes as #<frame> lines), so RELIFT_INPUT_SCRIPT=@<file> plays it back. Empty: off",
            Value::String(String::new()),
            SettingKind::String,
        ),
        s(
            "debug.menu_shots",
            "Menu pictures (debugging)",
            "Debugging: <folder> where an input script's menu.shot step writes the window as the player sees it as window-<frame>.png (the game, with relift's menu over it when open) and relift's menu as menu-<frame>.png. Empty: none",
            Value::String(String::new()),
            SettingKind::String,
        ),
        s(
            "debug.headless_size",
            "Headless window size (debugging)",
            "Debugging: the window size, <width>x<height> in pixels, a run without a window draws relift's menu and its window shots at. Empty: 1920x1080",
            Value::String(String::new()),
            SettingKind::String,
        ),
        s(
            "text_entry.text",
            "Typed text",
            "When set, the answer to every text the game asks for (a name, for one), given without showing the text entry panel. Empty: a run with a window and no input script shows the panel",
            Value::String(String::new()),
            SettingKind::String,
        ),
        s(
            "text_entry.default",
            "Default typed text",
            "The answer when the game asks for text, no panel can be shown (no window, or an input script drives the run) and the game offers no text of its own",
            Value::String("Player".into()),
            SettingKind::String,
        ),
        s(
            "text_entry.panel",
            "Text entry panel",
            "When the panel that takes typed text is shown: auto in a run with a window and no input script; always also when an input script drives the run (the run waits for the player); never answers from the settings at once",
            Value::String("auto".into()),
            SettingKind::Enum {
                choices: ["auto", "always", "never"].map(String::from).into(),
            },
        ),
        s(
            "save.dir",
            "Save folder",
            "Where the game's save data is kept. Empty: <user folder>/save when the program names an app, else next to the ROM for a cartridge and ./save for other programs",
            Value::String(String::new()),
            SettingKind::String,
        ),
        s(
            "vk.device",
            "Graphics card",
            "A part of the name of the host graphics device the game uses. Empty: the first device that can present",
            Value::String(String::new()),
            SettingKind::String,
        ),
        s(
            "stats.every",
            "Frame stats",
            "Every this many guest frames, log the frames per second, the process CPU and the CPU the presenting thread spent per frame over them. 0: off",
            Value::from(0),
            SettingKind::Int {
                min: 0,
                max: 1_000_000,
                step: 0,
            },
        ),
        s(
            "stats.trace",
            "Frame trace",
            "A file to write the frame trace to: vsyncs, presents and the points each guest layer traces, for finding why a vsync went without a new frame. Empty: off",
            Value::String(String::new()),
            SettingKind::String,
        ),
        s(
            "vk.keep_attachments",
            "Keep attachment contents",
            "Pass the game's DONT_CARE attachment load and store ops as LOAD and STORE, as the console keeps the contents. auto: only on host GPUs known to lose them (Apple)",
            Value::String("auto".into()),
            SettingKind::Enum {
                choices: ["auto", "on", "off"].map(String::from).into(),
            },
        ),
        s(
            "vk.decode_bc",
            "Decode compressed textures",
            "Give the host GPU BC1 to BC7 textures as uncompressed ones, decoded on the CPU at upload. auto: only the formats the host GPU cannot sample (Apple, some Adreno and Mali)",
            Value::String("auto".into()),
            SettingKind::Enum {
                choices: ["auto", "on", "off"].map(String::from).into(),
            },
        ),
        s(
            "input.joycon_mouse",
            "Joy-Con mouse",
            "Which Joy-Con a Switch 2 game sees as a mouse: right, left, auto (right unless the game asks only for left), or off. Games that do not use Joy-Con mouse are unaffected",
            Value::String("auto".into()),
            SettingKind::Enum {
                choices: ["auto", "right", "left", "off"].map(String::from).into(),
            },
        ),
        s(
            "input.joycon_mouse_speed",
            "Joy-Con mouse speed",
            "How many pointer units one host mouse count moves the Joy-Con mouse",
            Value::from(1.0),
            SettingKind::Float {
                min: 0.1,
                max: 10.0,
                step: 0.0,
            },
        ),
        s(
            "vi.follow_display",
            "Match the screen's refresh",
            "Keep the game's 60 Hz vsync in step with the display, where the host reports when it shows a frame, so no frame is shown twice or dropped when the display runs slightly off 60 Hz",
            Value::Bool(true),
            SettingKind::Bool,
        ),
        s(
            "nvn.memory",
            "Graphics memory pools",
            "How the game's graphics memory pools reach the host graphics device. import: the device uses the game's pages in place (needs VK_EXT_external_memory_host); placed: device memory takes the place of the game's pages at their own addresses (needs VK_EXT_map_memory_placed), so the game and the device share them as with an import; mirror: each pool gets a device copy that the layer keeps equal at the game's sync points, for devices with neither (some Android drivers, MoltenVK) and for GPU capture tools that hide them. auto: import where the device has it, else placed, else mirror",
            Value::String("auto".into()),
            SettingKind::Enum {
                choices: ["auto", "import", "mirror", "placed"]
                    .map(String::from)
                    .into(),
            },
        ),
        s(
            "kernel.layout",
            "Address space layout",
            "compact: the regions the game uses packed at the lowest bases, so less host address space is reserved; console: the console's exact region sizes",
            Value::String("compact".into()),
            SettingKind::Enum {
                choices: ["compact", "console"].map(String::from).into(),
            },
        ),
        s(
            "clock.fixed_step",
            "Fixed-step clock (testing)",
            "For tests: run one guest thread at a time on a guest clock that only the game's progress moves, so two runs with the same input script show the same frames. Slower; vi.follow_display is off",
            Value::Bool(false),
            SettingKind::Bool,
        ),
        s(
            "net.mode",
            "Local wireless play",
            "off: the game finds no one to play with nearby. lan: the game's local wireless sessions run over the host's network with the ldn_mitm LAN protocol, so other relift instances and consoles running ldn_mitm on the same network can join; the game's sockets reach only the members of the session it is in",
            Value::String("off".into()),
            SettingKind::Enum {
                choices: ["off", "lan"].map(String::from).into(),
            },
        ),
        s(
            "user.name",
            "Player name",
            "The name of the console's user, which the game shows for this player, also to other players in local wireless play (up to 31 bytes). Empty: relift",
            Value::String(String::new()),
            SettingKind::String,
        ),
        s(
            "net.interface",
            "Network for local play",
            "The host network interface (a name or one of its IPv4 addresses) local wireless play uses. Empty: the first interface that is up and has an IPv4 address that is not loopback",
            Value::String(String::new()),
            SettingKind::String,
        ),
        s(
            "cpu.pac",
            "Pointer authentication cipher",
            "fast is a keyed hash; qarma5 is the console's QARMA5. A game sees the same behavior with either, since it cannot learn the keys",
            Value::String("fast".into()),
            SettingKind::Enum {
                choices: ["fast", "qarma5"].map(String::from).into(),
            },
        ),
        s(
            "cpu.pac_seed",
            "Pointer authentication key seed",
            "The seed of the process's pointer authentication keys, which the console picks at random",
            Value::from(0),
            SettingKind::Int {
                min: 0,
                max: i64::MAX,
                step: 0,
            },
        ),
        s(
            "debug.hang_after",
            "Hang report after",
            "Debugging: write the hang report to the log, once per stall, when a guest thread has waited for one mutex longer than this many seconds and no guest thread was woken for as long. 0: off (SIGUSR2 still asks for a report)",
            Value::from(60),
            SettingKind::Int {
                min: 0,
                max: 86400,
                step: 0,
            },
        ),
        s(
            "system.console_mode",
            "Console mode",
            "Whether the console is docked to a TV or held in the hands, which the game reads as the console's operation and performance mode. docked: the game renders for a TV, usually sharper and costlier on the GPU; handheld: it renders for the built-in screen, usually lighter. The same default on every host. A run can switch while the game runs (rl_am_set_operation_mode, or the input script controls console.docked and console.handheld)",
            Value::String("handheld".into()),
            SettingKind::Enum {
                choices: ["handheld", "docked"].map(String::from).into(),
            },
        ),
        s(
            "system.language",
            "Game language",
            "The console's language, which the game reads to pick its texts and voices (set's language code and am's desired language). A game without that language falls back to its own choice",
            Value::String("en-US".into()),
            SettingKind::Enum {
                choices: [
                    "ja", "en-US", "fr", "de", "it", "es", "zh-CN", "ko", "nl", "pt", "ru",
                    "zh-TW", "en-GB", "fr-CA", "es-419", "zh-Hans", "zh-Hant", "pt-BR",
                ]
                .map(String::from)
                .into(),
            },
        ),
        Setting {
            apply: Apply::Live,
            ..s(
                "nfc.tag",
                "Synthetic NFC tag",
                "Path to a relift synthetic NFC fixture. Use Tap tag to present the selected fixture.",
                Value::String(String::new()),
                SettingKind::String,
            )
        },
        s(
            "nfc.tap",
            "Tap tag",
            "Present the selected synthetic fixture to the virtual reader.",
            Value::Null,
            SettingKind::Action {
                button: "Tap".into(),
                opens: String::new(),
            },
        ),
        s(
            "nfc.remove",
            "Remove tag",
            "Remove the current tag from the virtual reader.",
            Value::Null,
            SettingKind::Action {
                button: "Remove".into(),
                opens: String::new(),
            },
        ),
    ];
    for d in &mut v {
        if matches!(
            d.key.as_str(),
            "video.present_mode"
                | "video.fullscreen"
                | "video.fullscreen_display"
                | "system.console_mode"
                | "video.frame_limit"
                | "video.frame_generation"
                | "video.frame_pacing"
                | "audio.volume"
                | "audio.output"
                | "audio.mute_background"
                | "menu.shortcut"
                | "menu.pad_button"
        ) {
            d.apply = Apply::Live;
        }
    }
    v
}

/// The setting of the Game Boy layer (`runtime/guests/gb/exact/settings.c`), which
/// a test keeps equal to its declaration.
#[must_use]
pub fn gb_settings() -> Vec<Setting> {
    vec![Setting {
        key: "video.gb_color_correction".into(),
        label: "Color correction".into(),
        description: "Shows the colours as the LCD of the console does. Off: the plain expansion of the 5-bit channels the game writes".into(),
        apply: Apply::Start,
        default: Value::Bool(true),
        kind: SettingKind::Bool,
        ui: runtime_ui("video.gb_color_correction"),
    }]
}

/// The setting of the Vectrex layer (`runtime/guests/vectrex/draw.c`), which
/// a test keeps equal to its declaration.
#[must_use]
pub fn vectrex_settings() -> Vec<Setting> {
    vec![Setting {
        key: "video.vectrex_style".into(),
        label: "Vector style".into(),
        description: "How the lines the beam draws look. sharp: thin lines at the brightness of the beam; glow: the same with a soft halo, where the beam lingers shining more; phosphor: glow, with lines fading after the beam has passed".into(),
        apply: Apply::Live,
        default: Value::String("glow".into()),
        kind: SettingKind::Enum {
            choices: ["sharp", "glow", "phosphor"].map(String::from).into(),
        },
        ui: runtime_ui("video.vectrex_style"),
    }]
}

/// The settings of the Nintendo DS layer (`runtime/guests/nds/settings.c`),
/// which a test keeps equal to their declaration.
#[must_use]
pub fn nds_settings() -> Vec<Setting> {
    let s = |key: &str, label: &str, description: &str, default: Value, kind| Setting {
        key: key.into(),
        label: label.into(),
        description: description.into(),
        apply: Apply::Live,
        default,
        kind,
        ui: runtime_ui(key),
    };
    vec![
        Setting {
            key: "rtc.time".into(),
            label: "RTC start time".into(),
            description: "Clock start as YYYY-MM-DD HH:MM:SS from 2000 through 2099; empty uses host local time".into(),
            apply: Apply::Start,
            default: Value::String(String::new()),
            kind: SettingKind::String,
            ui: runtime_ui("rtc.time"),
        },
        Setting {
            key: "console.mode".into(),
            label: "Console mode".into(),
            description: "The console a DSi cartridge starts as. auto: DSi mode, which both DSi-enhanced and DSi-exclusive cartridges run in; ds: DS mode, for a DSi-enhanced cartridge only (a DSi-exclusive one does not run in DS mode); dsi: DSi mode. A DS cartridge always runs in DS mode".into(),
            apply: Apply::Start,
            default: Value::String("auto".into()),
            kind: SettingKind::Enum {
                choices: ["auto", "ds", "dsi"].map(String::from).into(),
            },
            ui: runtime_ui("console.mode"),
        },
        Setting {
            key: "dsi.sd".into(),
            label: "DSi SD card".into(),
            description: "DSi SD card: image file or native FAT32 seed folder. Empty: no card. Image edits are in place. Folder edits persist only in .relift-sd inside the folder, not in seed files. Reopening requires the same seed.".into(),
            apply: Apply::Start,
            default: Value::String(String::new()),
            kind: SettingKind::String,
            ui: runtime_ui("dsi.sd"),
        },
        Setting {
            key: "dsi.nand".into(),
            label: "DSi NAND".into(),
            description: "DSi eMMC: decrypted NAND image or native seed folder with main and photo. Empty: no eMMC. Image edits are in place. Folder edits persist only in .relift-nand inside the folder, not in seed files. Reopening requires the same seed.".into(),
            apply: Apply::Start,
            default: Value::String(String::new()),
            kind: SettingKind::String,
            ui: runtime_ui("dsi.nand"),
        },
        Setting {
            key: "dsi.microphone".into(),
            label: "DSi capture opt-in".into(),
            description: "Process setting RELIFT_DSI_MIC=true allows the DSi title to read the host microphone".into(),
            apply: Apply::Start,
            default: Value::Bool(false),
            kind: SettingKind::Bool,
            ui: runtime_ui("dsi.microphone"),
        },
        Setting {
            key: "save.type".into(),
            label: "Backup chip".into(),
            description: "The cartridge's backup chip when no save file names it by its length: auto, eeprom512, eeprom8k, eeprom64k, eeprom128k, fram8k, fram32k, flash256k, flash512k or flash1m".into(),
            apply: Apply::Start,
            default: Value::String(String::new()),
            kind: SettingKind::String,
            ui: runtime_ui("save.type"),
        },
        Setting {
            key: "dsi.camera_image".into(),
            label: "DSi camera image".into(),
            description: "An 8-bit P6 PPM image up to 640x480, only from RELIFT_DSI_CAMERA_IMAGE. Empty: grey bars. No host camera.".into(),
            apply: Apply::Start,
            default: Value::String(String::new()),
            kind: SettingKind::String,
            ui: runtime_ui("dsi.camera_image"),
        },
        s(
            "video.nds_layout",
            "Screen layout",
            "How the two screens share a window. auto: stacked in a tall window, else whichever of stacked, side by side and large top shows the most picture, with the bottom screen at least twice its size where that is possible; stacked: the top screen above the bottom one, as the console holds them; side_by_side: the top screen left of the bottom one; large_top and large_bottom: that screen at twice the size and the other one small beside or below it; top_only and bottom_only: one screen, swapped with the Swap screens control",
            Value::String("auto".into()),
            SettingKind::Enum {
                choices: [
                    "auto",
                    "stacked",
                    "side_by_side",
                    "large_top",
                    "large_bottom",
                    "top_only",
                    "bottom_only",
                ]
                .map(String::from)
                .into(),
            },
        ),
        s(
            "video.nds_displays",
            "Displays",
            "What the displays show when the device has a second one. auto: the top screen on the first display and the bottom screen on the second; swapped: the other way round; top_both and bottom_both: that screen on both displays; single: only the first display, with the screen layout",
            Value::String("auto".into()),
            SettingKind::Enum {
                choices: ["auto", "swapped", "top_both", "bottom_both", "single"]
                    .map(String::from)
                    .into(),
            },
        ),
        s(
            "video.nds_integer_scale",
            "Whole-number scaling",
            "Scales the screens by the largest whole multiple that fits the window, so every pixel keeps its size. Off: they fill the window with their shape kept",
            Value::Bool(false),
            SettingKind::Bool,
        ),
        s(
            "video.nds_lcd_response",
            "LCD response",
            "Shows a pixel that alternates between two colors on every frame as their mean, the way the console's slow LCD does, so a game's flicker transparency looks steady. A pixel that moves or changes for good is not touched. Off: every frame is shown as drawn",
            Value::Bool(true),
            SettingKind::Bool,
        ),
    ]
}

/// The settings of the on-screen controller (`runtime/core/touchpad.c`).
/// The editor's saved places (`input.touch_pad.layout.*`) are not listed.
#[must_use]
pub fn touch_pad_settings() -> Vec<Setting> {
    let s = |key: &str, label: &str, description: &str, default: Value, kind| Setting {
        key: key.into(),
        label: label.into(),
        description: description.into(),
        apply: Apply::Live,
        default,
        kind,
        ui: runtime_ui(key),
    };
    vec![
        s(
            "input.touch_pad.show",
            "Show",
            "Automatic shows the on-screen controller only while no controller is connected",
            Value::String("auto".into()),
            SettingKind::Enum {
                choices: ["auto", "always", "never"].map(String::from).into(),
            },
        ),
        s(
            "input.touch_pad.opacity",
            "Opacity",
            "How see-through the buttons are",
            Value::from(45),
            SettingKind::Int {
                min: 20,
                max: 100,
                step: 1,
            },
        ),
        s(
            "input.touch_pad.size",
            "Button size",
            "Bigger buttons are easier to hit",
            Value::from(100),
            SettingKind::Int {
                min: 70,
                max: 150,
                step: 1,
            },
        ),
        s(
            "input.touch_pad.haptics",
            "Vibrate on press",
            "A short tick when a button goes down",
            Value::Bool(true),
            SettingKind::Bool,
        ),
    ]
}

/// The settings of the mouse and the button prompts (`runtime/core/mouse.c`
/// and `runtime/core/input.c`).
#[must_use]
pub fn input_settings() -> Vec<Setting> {
    let s = |key: &str, label: &str, description: &str, default: Value, kind| Setting {
        key: key.into(),
        label: label.into(),
        description: description.into(),
        apply: Apply::Live,
        default,
        kind,
        ui: runtime_ui(key),
    };
    let choices = |names: &[&str]| SettingKind::Enum {
        choices: names.iter().map(|n| (*n).to_string()).collect(),
    };
    vec![
        s(
            "input.mouse.mode",
            "Mouse",
            "What the mouse does: off leaves it out, stick turns its motion into the look deflection that mouse:look_x and mouse:look_y bindings read, delta hands its motion to a program that turns a camera itself",
            Value::String("off".into()),
            choices(&["off", "stick", "delta"]),
        ),
        s(
            "input.mouse.sensitivity",
            "Mouse sensitivity",
            "How far the mouse's motion turns the camera, 1 being the default",
            Value::from(1.0),
            SettingKind::Float {
                min: 0.1,
                max: 5.0,
                step: 0.1,
            },
        ),
        s(
            "input.mouse.invert_x",
            "Flip mouse left and right",
            "Moving the mouse right turns left",
            Value::Bool(false),
            SettingKind::Bool,
        ),
        s(
            "input.mouse.invert_y",
            "Flip mouse up and down",
            "Moving the mouse up looks down",
            Value::Bool(false),
            SettingKind::Bool,
        ),
        s(
            "input.mouse.capture",
            "Capture the mouse",
            "A click in the window hides and holds the mouse while something reads its motion; Escape lets it go",
            Value::Bool(true),
            SettingKind::Bool,
        ),
        s(
            "input.prompts",
            "Button prompts",
            "Which controller's buttons a game's prompts show: auto follows the gamepad in use (the keyboard's with none)",
            Value::String("auto".into()),
            choices(&[
                "auto",
                "keyboard",
                "xbox",
                "playstation4",
                "playstation5",
                "switch",
                "steam",
            ]),
        ),
        s(
            "input.left_stick_dead_zone",
            "Left stick dead zone",
            "How far in percent the left stick moves from center, in any direction, before the game sees it (the stick read as a pair, so it does not snap to an axis); 0 leaves it as the controller reports it. The game's own dead zone still follows",
            Value::from(0),
            SettingKind::Int {
                min: 0,
                max: 50,
                step: 1,
            },
        ),
        s(
            "input.right_stick_dead_zone",
            "Right stick dead zone",
            "How far in percent the right stick moves from center, in any direction, before the game sees it (the stick read as a pair, so it does not snap to an axis); 0 leaves it as the controller reports it. The game's own dead zone still follows",
            Value::from(0),
            SettingKind::Int {
                min: 0,
                max: 50,
                step: 1,
            },
        ),
        s(
            "input.measure_dead_zones",
            "Measure stick dead zones",
            "Press it, move both sticks all the way around for 3 seconds, then let go and keep your hands off for 2 seconds: each stick's dead zone is set just past where it rests",
            Value::Null,
            SettingKind::Action {
                button: "Measure".into(),
                opens: String::new(),
            },
        ),
        s(
            "input.pad_background",
            "Controller in background",
            "Controllers play the game while another window has the focus (streaming, a second screen); the keyboard and mouse still need the game's window",
            Value::Bool(false),
            SettingKind::Bool,
        ),
        s(
            "input.menu",
            "Additional menu bindings",
            "Additional shortcuts for opening the menu; join inputs with & and add a hold such as @250ms",
            Value::String(String::new()),
            SettingKind::KeyBinding,
        ),
    ]
}

/// Runtime settings declared by the Switch layer and its Vulkan forwarding, not by the core.
/// [`section`] leaves them out and [`switch_section`] keeps them.
pub const SWITCH_ONLY: &[&str] = &[
    "vk.keep_attachments",
    "vk.decode_bc",
    "input.joycon_mouse",
    "input.joycon_mouse_speed",
    "vi.follow_display",
    "nvn.memory",
    "kernel.layout",
    "clock.fixed_step",
    "net.mode",
    "user.name",
    "net.interface",
    "cpu.pac",
    "cpu.pac_seed",
    "debug.hang_after",
    "system.console_mode",
    "system.language",
    "nfc.tag",
    "nfc.tap",
    "nfc.remove",
];

/// The `settings` section of the self-description for a Switch or Switch 2
/// game's settings.
#[must_use]
pub fn switch_section(game: Vec<Setting>) -> relift_info::Settings {
    relift_info::Settings {
        runtime: runtime_settings()
            .into_iter()
            .chain(touch_pad_settings())
            .chain(input_settings())
            .collect(),
        game,
    }
}

/// The `settings` section of the self-description for a game of any other
/// guest: [`switch_section`] without [`SWITCH_ONLY`].
#[must_use]
pub fn section(game: Vec<Setting>) -> relift_info::Settings {
    let mut s = switch_section(game);
    s.runtime.retain(|r| !SWITCH_ONLY.contains(&r.key.as_str()));
    s
}

/// [`section`] for a Game Boy or Game Boy Color game, whose runtime also
/// declares [`gb_settings`].
#[must_use]
pub fn gb_section(game: Vec<Setting>) -> relift_info::Settings {
    let mut s = section(game);
    s.runtime.extend(gb_settings());
    s
}

/// [`section`] for a Vectrex game, whose runtime also declares
/// [`vectrex_settings`].
#[must_use]
pub fn vectrex_section(game: Vec<Setting>) -> relift_info::Settings {
    let mut s = section(game);
    s.runtime.extend(vectrex_settings());
    s
}

/// [`section`] for a Nintendo DS game, whose runtime also declares
/// [`nds_settings`].
#[must_use]
pub fn nds_section(game: Vec<Setting>) -> relift_info::Settings {
    let mut s = section(game);
    s.runtime.extend(nds_settings());
    s
}

fn text(t: &toml::Table, key: &str, what: &str) -> Result<String, BoxError> {
    match t.get(key) {
        None => Ok(String::new()),
        Some(toml::Value::String(s)) => Ok(s.clone()),
        Some(_) => Err(format!("{what}: {key} must be a string").into()),
    }
}

fn int(t: &toml::Table, key: &str, what: &str) -> Result<Option<i64>, BoxError> {
    match t.get(key) {
        None => Ok(None),
        Some(toml::Value::Integer(i)) => Ok(Some(*i)),
        Some(_) => Err(format!("{what}: {key} must be an integer").into()),
    }
}

fn float(t: &toml::Table, key: &str, what: &str) -> Result<Option<f64>, BoxError> {
    match t.get(key) {
        None => Ok(None),
        Some(toml::Value::Float(f)) if f.is_finite() => Ok(Some(*f)),
        Some(toml::Value::Integer(i)) => Ok(Some(*i as f64)),
        Some(_) => Err(format!("{what}: {key} must be a finite number").into()),
    }
}

pub(crate) fn setting(key: &str, t: &toml::Table) -> Result<Setting, BoxError> {
    let what = format!("settings.{key}");
    if !key_ok(key) {
        return Err(format!(
            "{what}: a key is lowercase letters, digits, '_' and '.', starting with a letter"
        )
        .into());
    }
    if key.starts_with("bind.") {
        return Err(format!("{what}: keys starting with bind. belong to the input ports").into());
    }
    let known: &[&str] = &[
        "type",
        "label",
        "description",
        "apply",
        "default",
        "min",
        "max",
        "step",
        "choices",
        "choice_labels",
        "choice_help",
        "audience",
        "page",
        "order",
        "hosts",
        "help",
        "section",
        "mod",
        "shown_when",
        "locked_when",
        "locked_note",
        "number_format",
        "button",
        "opens",
    ];
    if let Some(k) = t.keys().find(|k| !known.contains(&k.as_str())) {
        return Err(format!("{what}: unknown field {k}").into());
    }
    let apply = match text(t, "apply", &what)?.as_str() {
        "" | "start" => Apply::Start,
        "live" => Apply::Live,
        o => return Err(format!("{what}: apply must be \"start\" or \"live\", not {o:?}").into()),
    };
    let ty = text(t, "type", &what)?;
    let (kind, default) = match ty.as_str() {
        "bool" => match t.get("default") {
            None => (SettingKind::Bool, Value::Bool(false)),
            Some(toml::Value::Boolean(b)) => (SettingKind::Bool, Value::Bool(*b)),
            Some(_) => return Err(format!("{what}: the default of a bool is true or false").into()),
        },
        "int" => {
            let (min, max) = (int(t, "min", &what)?, int(t, "max", &what)?);
            let (Some(min), Some(max)) = (min, max) else {
                return Err(format!("{what}: an int needs min and max").into());
            };
            let step = int(t, "step", &what)?.unwrap_or(0);
            let d = int(t, "default", &what)?.unwrap_or(min);
            if min > max || step < 0 || d < min || d > max {
                return Err(format!(
                    "{what}: the range {min}..{max} is empty, the step is negative or the default {d} is outside it"
                )
                .into());
            }
            if step > 0 && (d - min) % step != 0 {
                return Err(format!("{what}: the default {d} is not on the step {step}").into());
            }
            (SettingKind::Int { min, max, step }, Value::from(d))
        }
        "float" => {
            let (min, max) = (float(t, "min", &what)?, float(t, "max", &what)?);
            let (Some(min), Some(max)) = (min, max) else {
                return Err(format!("{what}: a float needs min and max").into());
            };
            let step = float(t, "step", &what)?.unwrap_or(0.0);
            let d = float(t, "default", &what)?.unwrap_or(min);
            if min > max || step < 0.0 || d < min || d > max {
                return Err(format!(
                    "{what}: the range {min}..{max} is empty, the step is negative or the default {d} is outside it"
                )
                .into());
            }
            (
                SettingKind::Float { min, max, step },
                serde_json::Number::from_f64(d).map_or(Value::Null, Value::Number),
            )
        }
        "enum" => {
            let Some(toml::Value::Array(a)) = t.get("choices") else {
                return Err(format!("{what}: an enum needs a list of choices").into());
            };
            let choices: Vec<String> = a
                .iter()
                .map(|v| v.as_str().map(str::to_string))
                .collect::<Option<_>>()
                .ok_or_else(|| format!("{what}: choices are strings"))?;
            if choices.is_empty() || choices.iter().collect::<BTreeSet<_>>().len() != choices.len()
            {
                return Err(format!("{what}: choices are not empty and not repeated").into());
            }
            let d = if t.contains_key("default") {
                text(t, "default", &what)?
            } else {
                choices[0].clone()
            };
            if !choices.contains(&d) {
                return Err(format!("{what}: the default {d:?} is not one of the choices").into());
            }
            (SettingKind::Enum { choices }, Value::String(d))
        }
        "string" => (
            SettingKind::String,
            Value::String(text(t, "default", &what)?),
        ),
        "key_binding" => {
            let d = text(t, "default", &what)?;
            if let Err(e) = relift_input::HostInput::parse_list(&d) {
                return Err(
                    format!("{what}: the default {d:?} is not a list of host inputs: {e}").into(),
                );
            }
            (SettingKind::KeyBinding, Value::String(d))
        }
        "action" => {
            if t.contains_key("default") {
                return Err(format!("{what}: an action has no default: it keeps nothing").into());
            }
            (
                SettingKind::Action {
                    button: text(t, "button", &what)?,
                    opens: text(t, "opens", &what)?,
                },
                Value::Null,
            )
        }
        "" => return Err(format!("{what}: no type").into()),
        o => {
            return Err(format!(
                "{what}: type {o:?} is not bool, int, float, enum, string, key_binding or action"
            )
            .into());
        }
    };
    let ui = ui_fields(t, &kind, &what)?;
    Ok(Setting {
        key: key.to_string(),
        label: text(t, "label", &what)?,
        description: text(t, "description", &what)?,
        apply,
        default,
        kind,
        ui,
    })
}

fn texts(t: &toml::Table, key: &str, what: &str) -> Result<Vec<String>, BoxError> {
    match t.get(key) {
        None => Ok(Vec::new()),
        Some(toml::Value::Array(a)) => a
            .iter()
            .map(|v| v.as_str().map(str::to_string))
            .collect::<Option<_>>()
            .ok_or_else(|| format!("{what}: {key} is a list of strings").into()),
        Some(_) => Err(format!("{what}: {key} is a list of strings").into()),
    }
}

/// The settings screen's fields of a `[settings.<key>]` table: `help`, `page`, `order`, `audience` (player,
/// advanced or debug), `hosts` (desktop, android, ios) and, for an enum, `choice_labels` and `choice_help`.
fn ui_fields(t: &toml::Table, kind: &SettingKind, what: &str) -> Result<SettingUi, BoxError> {
    let audience = match text(t, "audience", what)?.as_str() {
        "" | "player" => Audience::Player,
        "advanced" => Audience::Advanced,
        "debug" => Audience::Debug,
        o => {
            return Err(
                format!("{what}: audience must be player, advanced or debug, not {o:?}").into(),
            );
        }
    };
    let hosts = texts(t, "hosts", what)?;
    if let Some(h) = hosts
        .iter()
        .find(|h| !matches!(h.as_str(), "desktop" | "android" | "ios"))
    {
        return Err(format!("{what}: hosts are desktop, android or ios, not {h:?}").into());
    }
    let order = int(t, "order", what)?.unwrap_or(0);
    let order = i32::try_from(order).map_err(|_| format!("{what}: order {order} is too large"))?;
    let (choice_labels, choice_help) = (
        texts(t, "choice_labels", what)?,
        texts(t, "choice_help", what)?,
    );
    let n = match kind {
        SettingKind::Enum { choices } => choices.len(),
        _ if choice_labels.is_empty() && choice_help.is_empty() => 0,
        _ => return Err(format!("{what}: choice_labels and choice_help are for an enum").into()),
    };
    for (name, list) in [
        ("choice_labels", &choice_labels),
        ("choice_help", &choice_help),
    ] {
        if !list.is_empty() && list.len() != n {
            return Err(
                format!("{what}: {name} needs one entry for each of the {n} choices").into(),
            );
        }
    }
    if choice_labels.iter().any(String::is_empty) {
        return Err(format!("{what}: choice_labels needs words for every choice").into());
    }
    Ok(SettingUi {
        choice_labels,
        choice_help,
        audience,
        page: text(t, "page", what)?,
        order,
        hosts,
        scope: Scope::Game,
        help: text(t, "help", what)?,
        guests: Vec::new(),
        section: text(t, "section", what)?,
        owner: text(t, "mod", what)?,
        shown_when: text(t, "shown_when", what)?,
        locked_when: text(t, "locked_when", what)?,
        locked_note: text(t, "locked_note", what)?,
        number_format: text(t, "number_format", what)?,
    })
}

/// The settings of a relift.toml text, in key order.
///
/// # Errors
///
/// The text is not TOML, or a `[settings.<key>]` table is malformed.
pub fn parse(game_toml: &str) -> Result<Vec<Setting>, BoxError> {
    let doc: toml::Table = game_toml.parse().map_err(|e| format!("relift.toml: {e}"))?;
    let Some(settings) = doc.get("settings") else {
        return Ok(Vec::new());
    };
    let toml::Value::Table(settings) = settings else {
        return Err("relift.toml: settings must be a table of settings".into());
    };
    let out: Vec<Setting> = settings
        .iter()
        .map(|(k, v)| match v {
            toml::Value::Table(t) => setting(k, t),
            _ => Err(format!("settings.{k} must be a table").into()),
        })
        .collect::<Result<_, _>>()?;
    let bundled: Vec<&str> = doc
        .get("mods")
        .and_then(|m| m.get("bundled"))
        .and_then(toml::Value::as_array)
        .map(|a| {
            a.iter()
                .filter_map(|m| m.get("name").and_then(toml::Value::as_str))
                .collect()
        })
        .unwrap_or_default();
    for s in &out {
        if !s.ui.owner.is_empty() && !bundled.contains(&s.ui.owner.as_str()) {
            return Err(format!(
                "settings.{}: mod {:?} is not a [[mods.bundled]] name",
                s.key, s.ui.owner
            )
            .into());
        }
    }
    Ok(out)
}

/// The settings of the relift.toml at `path`; none when the file is absent.
///
/// # Errors
///
/// The file cannot be read or [`parse`] fails.
pub fn read(path: &Path) -> Result<Vec<Setting>, BoxError> {
    match std::fs::read_to_string(path) {
        Ok(t) => parse(&t),
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => Ok(Vec::new()),
        Err(e) => Err(format!("{}: {e}", path.display()).into()),
    }
}

fn c_str(s: &str) -> String {
    let mut o = String::from("\"");
    for b in s.bytes() {
        match b {
            b'"' => o.push_str("\\\""),
            b'\\' => o.push_str("\\\\"),
            b'\n' => o.push_str("\\n"),
            0x20..=0x7e => o.push(b as char),
            _ => {
                let _ = write!(o, "\\{b:03o}");
            }
        }
    }
    o.push('"');
    o
}

fn flatten(prefix: &str, t: &toml::Table, out: &mut Vec<(String, toml::Value)>) {
    for (k, v) in t {
        let key = if prefix.is_empty() {
            k.clone()
        } else {
            format!("{prefix}.{k}")
        };
        match v {
            toml::Value::Table(inner) => flatten(&key, inner, out),
            _ => out.push((key, v.clone())),
        }
    }
}

/// The game's defaults for relift's own settings: the `[defaults]` table of
/// a relift.toml text (`input.mouse.mode = "stick"`, dotted keys or nested
/// tables alike), each checked against `relift` (the guest's run-time
/// settings) and given as (key, value text) in key order.
///
/// # Errors
///
/// The text is not TOML, `defaults` is not a table, a key is not one of
/// relift's settings (a game setting takes its default from its own
/// `default`), a port binding (which takes its default from the game's ports), or
/// a value does not fit the setting's type, range, step or choices.
pub fn parse_defaults(
    game_toml: &str,
    relift: &[Setting],
) -> Result<Vec<(String, String)>, BoxError> {
    let doc: toml::Table = game_toml.parse().map_err(|e| format!("relift.toml: {e}"))?;
    let Some(d) = doc.get("defaults") else {
        return Ok(Vec::new());
    };
    let toml::Value::Table(d) = d else {
        return Err(
            "relift.toml: defaults must be a table of relift setting keys and values".into(),
        );
    };
    let mut flat = Vec::new();
    flatten("", d, &mut flat);
    let game: BTreeSet<String> = parse(game_toml)?.into_iter().map(|s| s.key).collect();
    let mut errors = Vec::new();
    let mut out = Vec::new();
    for (key, v) in flat {
        let what = format!("defaults.{key}");
        if game.contains(&key) {
            errors.push(format!(
                "{what}: {key} is a game setting; give its default in [settings.{key}]"
            ));
            continue;
        }
        let Some(s) = relift.iter().find(|s| s.key == key) else {
            let near = relift
                .iter()
                .map(|s| s.key.as_str())
                .min_by_key(|k| distance(k, &key))
                .filter(|k| distance(k, &key) <= 2);
            let hint = near.map_or(String::new(), |k| format!("; did you mean {k:?}?"));
            errors.push(format!("{what}: relift has no setting {key:?}{hint}"));
            continue;
        };
        let text = match (&s.kind, &v) {
            (SettingKind::Bool, toml::Value::Boolean(b)) => Ok(b.to_string()),
            (SettingKind::Int { min, max, step }, toml::Value::Integer(i)) => {
                if i < min || i > max || (*step > 0 && (i - min) % step != 0) {
                    Err(format!(
                        "{i} is outside {min}..{max} or not on its step {step}"
                    ))
                } else {
                    Ok(i.to_string())
                }
            }
            (
                SettingKind::Float { min, max, step },
                toml::Value::Float(_) | toml::Value::Integer(_),
            ) => {
                let f = v
                    .as_float()
                    .unwrap_or_else(|| v.as_integer().unwrap_or(0) as f64);
                let q = if *step > 0.0 { (f - min) / step } else { 0.0 };
                if !f.is_finite() || f < *min || f > *max || (q - q.round()).abs() > 1e-6 {
                    Err(format!(
                        "{f} is outside {min}..{max} or not on its step {step}"
                    ))
                } else {
                    Ok(format!("{f:?}"))
                }
            }
            (SettingKind::Enum { choices }, toml::Value::String(c)) => {
                if choices.contains(c) {
                    Ok(c.clone())
                } else {
                    Err(format!("{c:?} is not one of {}", choices.join(", ")))
                }
            }
            (SettingKind::String, toml::Value::String(t)) => Ok(t.clone()),
            (SettingKind::KeyBinding, _) if key.starts_with("bind.") => {
                Err("a port binding takes its default from the game's ports".into())
            }
            (SettingKind::KeyBinding, toml::Value::String(t)) => {
                relift_input::HostInput::parse_list(t)
                    .map(|_| t.clone())
                    .map_err(|e| format!("{t:?} is not a list of host inputs: {e}"))
            }
            (k, _) => Err(format!("the value is not a {}", type_name(k))),
        };
        match text {
            Ok(t) => out.push((key, t)),
            Err(e) => errors.push(format!("{what}: {e}")),
        }
    }
    if errors.is_empty() {
        out.sort();
        Ok(out)
    } else {
        Err(errors.join("\n").into())
    }
}

/// [`parse_defaults`] of the relift.toml at `path`; none when it is absent.
///
/// # Errors
///
/// The file cannot be read or [`parse_defaults`] fails.
pub fn read_defaults(path: &Path, relift: &[Setting]) -> Result<Vec<(String, String)>, BoxError> {
    match std::fs::read_to_string(path) {
        Ok(t) => parse_defaults(&t, relift),
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => Ok(Vec::new()),
        Err(e) => Err(format!("{}: {e}", path.display()).into()),
    }
}

/// The game's defaults of the relift.toml at `path` ([`read_defaults`]),
/// also laid over the run-time settings `relift` of a self-description, so
/// a launcher shows the game's default.
///
/// # Errors
///
/// As [`read_defaults`].
pub fn take_defaults(
    path: &Path,
    relift: &mut [Setting],
) -> Result<Vec<(String, String)>, BoxError> {
    let defaults = read_defaults(path, relift)?;
    for (k, v) in defaults.iter().cloned() {
        if let Some(s) = relift.iter_mut().find(|s| s.key == k) {
            s.default = match &s.kind {
                SettingKind::Bool => Value::Bool(v == "true"),
                SettingKind::Int { .. } => Value::from(v.parse::<i64>().unwrap_or(0)),
                SettingKind::Float { .. } => v
                    .parse::<f64>()
                    .ok()
                    .and_then(serde_json::Number::from_f64)
                    .map_or(Value::Null, Value::Number),
                _ => Value::String(v),
            };
        }
    }
    Ok(defaults)
}

/// One `[places]` entry of `relift.toml`: a relift setting the game shows on
/// a page of its own (`page`, under `section`, at `order`) instead of on
/// relift's page.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Place {
    /// The relift setting's key.
    pub key: String,
    /// The game's page.
    pub page: String,
    /// The heading it shows under there, empty for none.
    pub section: String,
    /// Its place on the page.
    pub order: i64,
    /// The game's label for the row, empty for relift's.
    pub label: String,
    /// The game's description (the row's help), empty for relift's.
    pub description: String,
    /// The game's words for an enum's choices, one per choice ("" keeps relift's); empty for relift's.
    pub choice_labels: Vec<String>,
}

/// The `[places]` of the project file text `game_toml`: each key a relift
/// setting, its table `page`, an optional `section`, `order`, `label` and
/// `description`.
///
/// # Errors
///
/// The text is not TOML, `places` or an entry is not a table, a key is not
/// one of relift's settings, or an entry has no page or a field of the
/// wrong type.
pub fn parse_places(game_toml: &str, relift: &[Setting]) -> Result<Vec<Place>, BoxError> {
    let doc: toml::Table = game_toml.parse().map_err(|e| format!("relift.toml: {e}"))?;
    let Some(p) = doc.get("places") else {
        return Ok(Vec::new());
    };
    let toml::Value::Table(p) = p else {
        return Err("relift.toml: places must be a table of relift setting keys".into());
    };
    let mut leaves = Vec::new();
    fn walk<'a>(prefix: &str, t: &'a toml::Table, out: &mut Vec<(String, &'a toml::Table)>) {
        for (k, v) in t {
            let key = if prefix.is_empty() {
                k.clone()
            } else {
                format!("{prefix}.{k}")
            };
            if let toml::Value::Table(sub) = v {
                if sub.contains_key("page") {
                    out.push((key, sub));
                } else {
                    walk(&key, sub, out);
                }
            }
        }
    }
    walk("", p, &mut leaves);
    let mut errors = Vec::new();
    let mut out = Vec::new();
    for (key, t) in leaves {
        let what = format!("places.{key}");
        if !relift.iter().any(|s| s.key == key) {
            errors.push(format!("{what}: relift has no setting {key:?}"));
            continue;
        }
        let page = t.get("page").and_then(|v| v.as_str()).unwrap_or("");
        let section = t.get("section").map(|v| v.as_str());
        let order = t.get("order").map(|v| v.as_integer());
        let label = t.get("label").map(|v| v.as_str());
        let description = t.get("description").map(|v| v.as_str());
        let choice_labels: Option<Option<Vec<String>>> = t.get("choice_labels").map(|v| {
            v.as_array().and_then(|a| {
                a.iter()
                    .map(|x| x.as_str().map(String::from))
                    .collect::<Option<Vec<_>>>()
            })
        });
        if let Some(Some(l)) = &choice_labels {
            let n = relift
                .iter()
                .find(|s| s.key == key)
                .and_then(|s| match &s.kind {
                    SettingKind::Enum { choices } => Some(choices.len()),
                    _ => None,
                });
            if n != Some(l.len()) {
                errors.push(format!(
                    "{what}: choice_labels gives {} words, and {key} {}",
                    l.len(),
                    n.map_or("is no choice setting".to_string(), |n| format!(
                        "has {n} choices"
                    ))
                ));
                continue;
            }
        }
        if page.is_empty()
            || choice_labels == Some(None)
            || section == Some(None)
            || order == Some(None)
            || label == Some(None)
            || description == Some(None)
        {
            errors.push(format!(
                "{what}: needs page (a string), and section, label and description strings, order an integer and choice_labels an array of strings when given"
            ));
            continue;
        }
        out.push(Place {
            key,
            page: page.to_string(),
            section: section.flatten().unwrap_or("").to_string(),
            order: order.flatten().unwrap_or(0),
            label: label.flatten().unwrap_or("").to_string(),
            description: description.flatten().unwrap_or("").to_string(),
            choice_labels: choice_labels.flatten().unwrap_or_default(),
        });
    }
    if errors.is_empty() {
        Ok(out)
    } else {
        Err(errors.join("\n").into())
    }
}

/// [`parse_places`] of the relift.toml at `path`; none when it is absent.
///
/// # Errors
///
/// The file cannot be read or [`parse_places`] fails.
pub fn read_places(path: &Path, relift: &[Setting]) -> Result<Vec<Place>, BoxError> {
    match std::fs::read_to_string(path) {
        Ok(t) => parse_places(&t, relift),
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => Ok(Vec::new()),
        Err(e) => Err(format!("{}: {e}", path.display()).into()),
    }
}

/// The C that places the game's `[places]` (from [`read_places`]) before
/// `main` runs; empty without any.
#[must_use]
pub fn places_c(places: &[Place]) -> String {
    if places.is_empty() {
        return String::new();
    }
    let mut s = String::from(
        "\n__attribute__((constructor)) static void rl_game_declare_places(void)\n{\n",
    );
    for p in places {
        let _ = writeln!(
            s,
            "    rl_settings_place({}, {}, {}, {}, {}, {});",
            c_str(&p.key),
            c_str(&p.page),
            c_str(&p.section),
            p.order,
            c_str(&p.label),
            c_str(&p.description)
        );
        if !p.choice_labels.is_empty() {
            let words: Vec<String> = p.choice_labels.iter().map(|w| c_str(w)).collect();
            let _ = writeln!(
                s,
                "    {{ static const char *const labels[] = {{ {} }}; rl_settings_place_choice_labels({}, labels, {}); }}",
                words.join(", "),
                c_str(&p.key),
                p.choice_labels.len()
            );
        }
    }
    s.push_str("}\n");
    s
}

/// The C that gives the runtime the game's `defaults` (from
/// [`read_defaults`]) before `main` runs; empty without any.
#[must_use]
pub fn defaults_c(defaults: &[(String, String)]) -> String {
    if defaults.is_empty() {
        return String::new();
    }
    let mut s = String::from("\nstatic const char *const rl_game_defaults[] = {\n");
    for (k, v) in defaults {
        let _ = writeln!(s, "    {}, {},", c_str(k), c_str(v));
    }
    let _ = write!(
        s,
        "}};\n\n__attribute__((constructor)) static void rl_game_declare_defaults(void)\n{{\n    rl_settings_game_defaults(rl_game_defaults, {});\n}}\n",
        defaults.len()
    );
    s
}

/// The C file that declares `settings` to the runtime before `main` runs.
#[must_use]
pub fn generate_c(settings: &[Setting]) -> String {
    let mut s = String::from(
        "/* Generated by relift: the game's settings. */\n#include <relift/settings.h>\n\n",
    );
    for (i, d) in settings.iter().enumerate() {
        if let SettingKind::Action { button, .. } = &d.kind
            && !button.is_empty()
        {
            let _ = writeln!(
                s,
                "static const char *const rl_game_choices_{i}[] = {{ {} }};",
                c_str(button)
            );
        }
        if let SettingKind::Enum { choices } = &d.kind {
            for (name, list) in [
                ("choices", choices),
                ("labels", &d.ui.choice_labels),
                ("help", &d.ui.choice_help),
            ] {
                if list.is_empty() {
                    continue;
                }
                let names: Vec<String> = list.iter().map(|c| c_str(c)).collect();
                let _ = writeln!(
                    s,
                    "static const char *const rl_game_{name}_{i}[] = {{ {} }};",
                    names.join(", ")
                );
            }
        }
    }
    s.push_str("\nstatic const rl_setting_def rl_game_settings[] = {\n");
    for (i, d) in settings.iter().enumerate() {
        let ty = match d.kind {
            SettingKind::Bool => "RL_SETTING_BOOL",
            SettingKind::Int { .. } => "RL_SETTING_INT",
            SettingKind::Float { .. } => "RL_SETTING_FLOAT",
            SettingKind::Enum { .. } => "RL_SETTING_ENUM",
            SettingKind::String => "RL_SETTING_STRING",
            SettingKind::KeyBinding => "RL_SETTING_BINDING",
            SettingKind::Action { .. } => "RL_SETTING_ACTION",
        };
        let _ = write!(
            s,
            "    {{ .key = {}, .type = {ty}, .label = {}, .description = {}",
            c_str(&d.key),
            c_str(&d.label),
            c_str(&d.description)
        );
        if d.apply == Apply::Live {
            s.push_str(", .apply = RL_APPLY_FRAME");
        } else if matches!(d.kind, SettingKind::Action { .. }) {
            s.push_str(", .apply = RL_APPLY_LIVE"); // a press acts at once, whatever its apply says
        }
        match &d.kind {
            SettingKind::Bool => {
                let _ = write!(
                    s,
                    ", .def_int = {}",
                    i32::from(d.default == Value::Bool(true))
                );
            }
            SettingKind::Int { min, max, step } => {
                let _ = write!(
                    s,
                    ", .def_int = {}, .min_int = {min}, .max_int = {max}, .step_int = {step}",
                    d.default.as_i64().unwrap_or(*min)
                );
            }
            SettingKind::Float { min, max, step } => {
                let _ = write!(
                    s,
                    ", .def_float = {:?}, .min_float = {min:?}, .max_float = {max:?}, .step_float = {step:?}",
                    d.default.as_f64().unwrap_or(*min)
                );
            }
            SettingKind::Enum { choices } => {
                let idx = choices
                    .iter()
                    .position(|c| Some(c.as_str()) == d.default.as_str())
                    .unwrap_or(0);
                let _ = write!(
                    s,
                    ", .def_int = {idx}, .choices = rl_game_choices_{i}, .nchoices = {}",
                    choices.len()
                );
            }
            SettingKind::String => {
                let _ = write!(
                    s,
                    ", .def_str = {}",
                    c_str(d.default.as_str().unwrap_or(""))
                );
            }
            SettingKind::KeyBinding => {
                let _ = write!(
                    s,
                    ", .def_str = {}",
                    c_str(d.default.as_str().unwrap_or(""))
                );
            }
            SettingKind::Action { button, opens } => {
                if !button.is_empty() {
                    let _ = write!(s, ", .choices = rl_game_choices_{i}, .nchoices = 1");
                }
                if !opens.is_empty() {
                    let _ = write!(s, ", .def_str = {}", c_str(opens));
                }
            }
        }
        let u = &d.ui;
        match u.audience {
            Audience::Player => {}
            Audience::Advanced => s.push_str(", .audience = RL_AUDIENCE_ADVANCED"),
            Audience::Debug => s.push_str(", .audience = RL_AUDIENCE_DEBUG"),
        }
        if !u.page.is_empty() {
            let _ = write!(s, ", .page = {}", c_str(&u.page));
        }
        if u.order != 0 {
            let _ = write!(s, ", .order = {}", u.order);
        }
        if !u.hosts.is_empty() {
            let bits: Vec<String> = u
                .hosts
                .iter()
                .map(|h| format!("RL_HOST_{}", h.to_ascii_uppercase()))
                .collect();
            let _ = write!(s, ", .hosts = {}", bits.join(" | "));
        }
        if !u.help.is_empty() {
            let _ = write!(s, ", .help = {}", c_str(&u.help));
        }
        if !u.section.is_empty() {
            let _ = write!(s, ", .section = {}", c_str(&u.section));
        }
        if !u.owner.is_empty() {
            let _ = write!(s, ", .owner = {}", c_str(&u.owner));
        }
        if !u.shown_when.is_empty() {
            let _ = write!(s, ", .shown_when = {}", c_str(&u.shown_when));
        }
        if !u.locked_when.is_empty() {
            let _ = write!(s, ", .locked_when = {}", c_str(&u.locked_when));
        }
        if !u.locked_note.is_empty() {
            let _ = write!(s, ", .locked_note = {}", c_str(&u.locked_note));
        }
        if !u.number_format.is_empty() {
            let _ = write!(s, ", .number_format = {}", c_str(&u.number_format));
        }
        if !u.choice_labels.is_empty() {
            let _ = write!(s, ", .choice_labels = rl_game_labels_{i}");
        }
        if !u.choice_help.is_empty() {
            let _ = write!(s, ", .choice_help = rl_game_help_{i}");
        }
        s.push_str(" },\n");
    }
    if settings.is_empty() {
        s.push_str("    { .key = \"\" },\n");
    }
    let _ = write!(
        s,
        "}};\n\n__attribute__((constructor)) static void rl_game_declare_settings(void)\n{{\n    rl_settings_declare(rl_game_settings, {});\n}}\n",
        settings.len()
    );
    s
}

/// A `relift_setting_*` read in an override source.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Read {
    /// The 1-based line.
    pub line: usize,
    /// The function name.
    pub func: String,
    /// The key literal, or `None` when the argument is not a string literal.
    pub key: Option<String>,
    /// The choice literal of `relift_setting_is(key, choice)`, or `None`.
    pub choice: Option<String>,
}

/// The plain string literal (no escapes) at `j` of `source` and the index
/// of the first non-blank after it.
fn literal(source: &str, j: usize) -> Option<(String, usize)> {
    let b = source.as_bytes();
    if b.get(j) != Some(&b'"') {
        return None;
    }
    let k = j + 1;
    let mut e = k;
    while e < b.len() && b[e] != b'"' && b[e] != b'\\' && b[e] != b'\n' {
        e += 1;
    }
    if b.get(e) != Some(&b'"') {
        return None;
    }
    let mut after = e + 1;
    while after < b.len() && b[after].is_ascii_whitespace() {
        after += 1;
    }
    Some((source[k..e].to_string(), after))
}

/// Every `relift_setting_*` call in `source`, skipping comments.
#[must_use]
pub fn reads_in(source: &str) -> Vec<Read> {
    let b = source.as_bytes();
    let mut out = Vec::new();
    let (mut i, mut line) = (0, 1);
    while i < b.len() {
        match b[i] {
            b'\n' => {
                line += 1;
                i += 1;
            }
            b'/' if b.get(i + 1) == Some(&b'/') => {
                while i < b.len() && b[i] != b'\n' {
                    i += 1;
                }
            }
            b'/' if b.get(i + 1) == Some(&b'*') => {
                i += 2;
                while i + 1 < b.len() && !(b[i] == b'*' && b[i + 1] == b'/') {
                    line += usize::from(b[i] == b'\n');
                    i += 1;
                }
                i += 2;
            }
            b'"' => {
                i += 1;
                while i < b.len() && b[i] != b'"' && b[i] != b'\n' {
                    i += if b[i] == b'\\' { 2 } else { 1 };
                }
                i += 1;
            }
            c if c == b'_' || c.is_ascii_alphabetic() => {
                let start = i;
                while i < b.len() && (b[i] == b'_' || b[i].is_ascii_alphanumeric()) {
                    i += 1;
                }
                let word = &source[start..i];
                if !word.starts_with("relift_") || !READS.iter().any(|(n, _)| *n == word) {
                    continue;
                }
                let mut j = i;
                while j < b.len() && b[j].is_ascii_whitespace() {
                    j += 1;
                }
                if b.get(j) != Some(&b'(') {
                    continue;
                }
                j += 1;
                while j < b.len() && b[j].is_ascii_whitespace() {
                    j += 1;
                }
                let first = literal(source, j);
                let key = first
                    .as_ref()
                    .filter(|(_, a)| matches!(b.get(*a), Some(b',' | b')')))
                    .map(|(k, _)| k.clone());
                let choice = (word == "relift_setting_is")
                    .then(|| {
                        let (_, a) = first.as_ref()?;
                        if b.get(*a) != Some(&b',') {
                            return None;
                        }
                        let mut c = a + 1;
                        while c < b.len() && b[c].is_ascii_whitespace() {
                            c += 1;
                        }
                        literal(source, c)
                            .filter(|(_, a)| b.get(*a) == Some(&b')'))
                            .map(|(s, _)| s)
                    })
                    .flatten();
                out.push(Read {
                    line,
                    func: word.to_string(),
                    key,
                    choice,
                });
            }
            _ => i += 1,
        }
    }
    out
}

/// Checks the reads of one source against `settings`; returns one message
/// per problem, each starting `file:line`.
#[must_use]
pub fn check_source(file: &str, source: &str, settings: &[Setting]) -> Vec<String> {
    check_source_with(file, source, settings, &[])
}

/// As [`check_source`], for a source that may also read relift's own
/// settings `relift` (a bundled mod's: `video.frame_cap`,
/// `input.mouse.mode`), each by its key and type.
#[must_use]
pub fn check_source_with(
    file: &str,
    source: &str,
    settings: &[Setting],
    relift: &[Setting],
) -> Vec<String> {
    let mut errors = Vec::new();
    for r in reads_in(source) {
        let Some(key) = &r.key else {
            errors.push(format!(
                "{file}:{}: {} needs a string literal key, so the build can check it",
                r.line, r.func
            ));
            continue;
        };
        let want = READS
            .iter()
            .find(|(n, _)| *n == r.func)
            .map_or("", |(_, t)| *t);
        let (found, by) = match settings.iter().find(|s| &s.key == key) {
            Some(s) => (Some(s), "relift.toml declares"),
            None => (relift.iter().find(|s| &s.key == key), "relift declares"),
        };
        match found {
            None => {
                let near = settings
                    .iter()
                    .chain(relift)
                    .map(|s| s.key.as_str())
                    .min_by_key(|k| distance(k, key))
                    .filter(|k| distance(k, key) <= 2);
                let hint = near.map_or(String::new(), |k| format!("; did you mean {k:?}?"));
                let whose = if relift.is_empty() {
                    "relift.toml does not declare"
                } else {
                    "neither relift.toml nor relift declares"
                };
                errors.push(format!(
                    "{file}:{}: {} reads {key:?}, which {whose}{hint}",
                    r.line, r.func
                ));
            }
            Some(s) if type_name(&s.kind) != want => errors.push(format!(
                "{file}:{}: {} reads {key:?}, which {by} as {}",
                r.line,
                r.func,
                type_name(&s.kind)
            )),
            Some(s) if r.func == "relift_setting_is" => {
                let SettingKind::Enum { choices } = &s.kind else {
                    continue;
                };
                match &r.choice {
                    None => errors.push(format!(
                        "{file}:{}: relift_setting_is needs a string literal choice, so the build can check it",
                        r.line
                    )),
                    Some(c) if !choices.contains(c) => errors.push(format!(
                        "{file}:{}: relift_setting_is: {c:?} is not a choice of {key:?} ({})",
                        r.line,
                        choices.join(", ")
                    )),
                    Some(_) => {}
                }
            }
            Some(_) => {}
        }
    }
    errors
}

fn distance(a: &str, b: &str) -> usize {
    let (a, b): (Vec<char>, Vec<char>) = (a.chars().collect(), b.chars().collect());
    let mut row: Vec<usize> = (0..=b.len()).collect();
    for (i, ca) in a.iter().enumerate() {
        let mut prev = row[0];
        row[0] = i + 1;
        for (j, cb) in b.iter().enumerate() {
            let cur = row[j + 1];
            row[j + 1] = (prev + usize::from(ca != cb)).min(row[j] + 1).min(cur + 1);
            prev = cur;
        }
    }
    row[b.len()]
}

pub(crate) fn sources_under(dir: &Path, out: &mut Vec<PathBuf>) -> std::io::Result<()> {
    let Ok(rd) = std::fs::read_dir(dir) else {
        return Ok(());
    };
    let mut entries: Vec<PathBuf> = rd.filter_map(|e| e.ok().map(|e| e.path())).collect();
    entries.sort();
    for p in entries {
        if p.is_dir() {
            sources_under(&p, out)?;
        } else if p
            .extension()
            .and_then(|e| e.to_str())
            .is_some_and(|e| matches!(e, "c" | "h" | "cc" | "cpp" | "cxx" | "hpp"))
        {
            out.push(p);
        }
    }
    Ok(())
}

/// Checks every C and C++ source under `dir` (the game's overrides folder);
/// a missing folder has nothing to check.
///
/// # Errors
///
/// One error listing every misspelled, undeclared or mistyped key.
pub fn check_dir(dir: &Path, settings: &[Setting]) -> Result<(), BoxError> {
    let mut files = Vec::new();
    sources_under(dir, &mut files)?;
    let mut errors = Vec::new();
    for f in &files {
        let src = std::fs::read_to_string(f).map_err(|e| format!("{}: {e}", f.display()))?;
        errors.extend(check_source(&f.display().to_string(), &src, settings));
    }
    if errors.is_empty() {
        Ok(())
    } else {
        Err(errors.join("\n").into())
    }
}

#[cfg(test)]
mod schema_tests;

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn every_runtime_setting_a_player_sees_has_a_page_and_words_for_its_choices() {
        let mut all = runtime_settings();
        all.extend(touch_pad_settings());
        all.extend(gb_settings());
        all.extend(nds_settings());
        all.extend(vectrex_settings());
        all.extend(crate::guests::runtime_settings());
        for s in &all {
            if s.ui.audience == Audience::Player {
                assert!(!s.ui.page.is_empty(), "{} has no page", s.key);
                assert!(!s.label.is_empty(), "{} has no label", s.key);
            }
            if let SettingKind::Enum { choices } = &s.kind {
                for list in [&s.ui.choice_labels, &s.ui.choice_help] {
                    assert!(list.is_empty() || list.len() == choices.len(), "{}", s.key);
                }
                if s.ui.audience == Audience::Player {
                    assert_eq!(
                        s.ui.choice_labels.len(),
                        choices.len(),
                        "{} needs choice words",
                        s.key
                    );
                }
            }
            for h in &s.ui.hosts {
                assert!(
                    matches!(h.as_str(), "desktop" | "android" | "ios"),
                    "{}",
                    s.key
                );
            }
        }
        let audience = |k: &str| all.iter().find(|s| s.key == k).unwrap().ui.audience;
        for k in [
            "renderdoc.capture",
            "stats.every",
            "video.present_trace",
            "clock.fixed_step",
            "cpu.pac",
        ] {
            assert_eq!(audience(k), Audience::Debug, "{k}");
        }
        for k in [
            "video.frame_cap",
            "text_entry.panel",
            "vk.decode_bc",
            "nvn.memory",
            "vk.keep_attachments",
            "kernel.layout",
        ] {
            assert_eq!(audience(k), Audience::Debug, "{k}");
        }
        for k in [
            "gpu.math",
            "picture.upscaler",
            "picture.aa",
            "video.present_mode",
            "net.mode",
        ] {
            assert_eq!(audience(k), Audience::Player, "{k}");
        }
    }

    #[test]
    fn a_game_setting_carries_its_screen_fields_into_the_c() {
        let toml = r#"
[settings.speed]
type = "enum"
choices = ["slow", "fast"]
choice_labels = ["Slow", "Fast"]
choice_help = ["As the console", ""]
page = "Game"
order = 5
help = "How fast text scrolls"
hosts = ["desktop"]
audience = "advanced"
"#;
        let s = parse(toml).unwrap();
        let u = &s[0].ui;
        assert_eq!(u.choice_labels, ["Slow", "Fast"]);
        assert_eq!(
            (u.page.as_str(), u.order, u.audience),
            ("Game", 5, Audience::Advanced)
        );
        assert_eq!(u.hosts, ["desktop"]);
        let c = generate_c(&s);
        assert!(
            c.contains("rl_game_labels_0[] = { \"Slow\", \"Fast\" };"),
            "{c}"
        );
        assert!(c.contains(
            ".audience = RL_AUDIENCE_ADVANCED, .page = \"Game\", .order = 5, .hosts = RL_HOST_DESKTOP, .help = \"How fast text scrolls\", .choice_labels = rl_game_labels_0, .choice_help = rl_game_help_0"
        ), "{c}");
        for bad in [
            "choice_labels = [\"Slow\"]",
            "audience = \"everyone\"",
            "hosts = [\"tv\"]",
            "choice_labels = [\"Slow\", \"\"]",
        ] {
            let t = format!(
                "[settings.speed]\ntype = \"enum\"\nchoices = [\"slow\", \"fast\"]\n{bad}\n"
            );
            assert!(parse(&t).is_err(), "{bad}");
        }
        assert!(parse("[settings.on]\ntype = \"bool\"\nchoice_labels = [\"On\"]\n").is_err());
    }

    #[test]
    fn an_action_is_a_button_with_its_word_and_no_default() {
        let s = parse(
            "[settings.mark]\ntype = \"action\"\nlabel = \"Mark position\"\nbutton = \"Mark\"\n",
        )
        .unwrap();
        assert_eq!(
            s[0].kind,
            SettingKind::Action {
                button: "Mark".into(),
                opens: String::new()
            }
        );
        let c = generate_c(&s);
        assert!(
            c.contains("static const char *const rl_game_choices_0[] = { \"Mark\" };"),
            "{c}"
        );
        assert!(
            c.contains(".type = RL_SETTING_ACTION, .label = \"Mark position\", .description = \"\", .apply = RL_APPLY_LIVE, .choices = rl_game_choices_0, .nchoices = 1"),
            "{c}"
        );
        assert!(parse("[settings.mark]\ntype = \"action\"\ndefault = 1\n").is_err());
        let e = parse("[settings.items]\ntype = \"action\"\nlabel = \"Inventory\"\nbutton = \"Edit items\"\nopens = \"Inventory\"\n").unwrap();
        assert!(
            generate_c(&e).contains(".nchoices = 1, .def_str = \"Inventory\""),
            "{}",
            generate_c(&e)
        );
        let reads = check_source("m.c", "if (relift_setting_pressed(\"mark\")) x();", &s);
        assert!(reads.is_empty(), "{reads:?}");
        let bad = check_source("m.c", "if (relift_setting_bool(\"mark\")) x();", &s);
        assert!(!bad.is_empty());
    }

    #[test]
    fn a_mods_own_row_names_its_mod_and_section() {
        let toml = r#"
[[mods.bundled]]
name = "recorder"
source = "mods/recorder.c"

[settings.record_pace]
type = "enum"
choices = ["off", "every"]
page = "Debug"
order = 20
section = "Input recording"
mod = "recorder"
"#;
        let s = parse(toml).unwrap();
        assert_eq!(
            (s[0].ui.section.as_str(), s[0].ui.owner.as_str()),
            ("Input recording", "recorder")
        );
        let c = generate_c(&s);
        assert!(
            c.contains(".section = \"Input recording\", .owner = \"recorder\""),
            "{c}"
        );
        let json = serde_json::to_value(&s[0]).unwrap();
        assert_eq!(json["mod"], "recorder");
        assert_eq!(json["section"], "Input recording");
        let e = parse(&toml.replace("mod = \"recorder\"", "mod = \"recorded\""))
            .unwrap_err()
            .to_string();
        assert!(e.contains("not a [[mods.bundled]] name"), "{e}");
    }

    #[test]
    fn a_row_shown_while_another_setting_has_a_value() {
        let toml = r#"
[settings.layout]
type = "enum"
choices = ["Edges", "Custom"]
page = "Graphics"

[settings.place_x]
type = "int"
min = -15
max = 15
page = "Graphics"
shown_when = "layout=Custom"
"#;
        let s = parse(toml).unwrap();
        let x = s.iter().find(|s| s.key == "place_x").unwrap();
        assert_eq!(x.ui.shown_when, "layout=Custom");
        let c = generate_c(&s);
        assert!(c.contains(".shown_when = \"layout=Custom\""), "{c}");
        assert_eq!(
            serde_json::to_value(x).unwrap()["shown_when"],
            "layout=Custom"
        );
    }

    #[test]
    fn a_game_boy_section_adds_the_colour_correction_after_the_runtime_ones() {
        let gb = gb_section(Vec::new());
        let plain = section(Vec::new());
        assert_eq!(gb.runtime.len(), plain.runtime.len() + 1);
        assert_eq!(gb.runtime[..plain.runtime.len()], plain.runtime[..]);
        let last = gb.runtime.last().unwrap();
        assert_eq!(last.key, "video.gb_color_correction");
        assert_eq!(last.default, Value::Bool(true));
    }

    #[test]
    fn a_ds_section_adds_the_backup_chip_and_screen_settings_after_the_runtime_ones() {
        let nds = nds_section(Vec::new());
        let plain = section(Vec::new());
        assert_eq!(nds.runtime[..plain.runtime.len()], plain.runtime[..]);
        let ds = &nds.runtime[plain.runtime.len()..];
        let keys: Vec<&str> = ds.iter().map(|s| s.key.as_str()).collect();
        assert_eq!(
            keys,
            [
                "rtc.time",
                "console.mode",
                "dsi.sd",
                "dsi.nand",
                "dsi.microphone",
                "save.type",
                "dsi.camera_image",
                "video.nds_layout",
                "video.nds_displays",
                "video.nds_integer_scale",
                "video.nds_lcd_response"
            ]
        );
        assert_eq!(ds[0].apply, Apply::Start);
        assert_eq!(ds[0].kind, SettingKind::String);
        assert_eq!(ds[0].default, Value::String(String::new()));
        assert_eq!(ds[0].ui.audience, Audience::Debug);
        assert_eq!(ds[1].apply, Apply::Start);
        assert_eq!(
            ds[1].kind,
            SettingKind::Enum {
                choices: ["auto", "ds", "dsi"].map(String::from).into()
            }
        );
        assert_eq!(ds[1].default, Value::String("auto".into()));
        assert_eq!(ds[1].ui.audience, Audience::Debug);
        let microphone = &ds[4];
        assert_eq!(microphone.apply, Apply::Start);
        assert_eq!(microphone.kind, SettingKind::Bool);
        assert_eq!(microphone.default, Value::Bool(false));
        assert_eq!(microphone.ui.audience, Audience::Debug);
        for path in [&ds[2], &ds[3], &ds[5]] {
            assert_eq!(path.apply, Apply::Start);
            assert_eq!(path.kind, SettingKind::String);
            assert_eq!(path.default, Value::String(String::new()));
            assert_eq!(path.ui.audience, Audience::Debug);
        }
        assert_eq!(
            parse_defaults("[defaults]\nrtc.time = '2024-02-29 12:34:56'", &nds.runtime).unwrap(),
            [("rtc.time".into(), "2024-02-29 12:34:56".into())]
        );
        assert_eq!(
            parse_defaults("[defaults]\nsave.type = 'eeprom512'", &nds.runtime).unwrap(),
            [("save.type".into(), "eeprom512".into())]
        );
    }

    #[test]
    fn dsi_camera_image_is_a_startup_debug_path() {
        let nds = nds_section(Vec::new());
        let camera = nds
            .runtime
            .iter()
            .find(|setting| setting.key == "dsi.camera_image")
            .unwrap();
        assert_eq!(camera.apply, Apply::Start);
        assert_eq!(camera.kind, SettingKind::String);
        assert_eq!(camera.default, Value::String(String::new()));
        assert_eq!(camera.ui.audience, Audience::Debug);
    }

    const GOOD: &str = r#"
[game]
guest = "switch"

[settings.fast_text]
type = "bool"
label = "Fast text"
default = true

[settings.scale]
type = "int"
min = 1
max = 9
step = 2
default = 3

[settings.gain]
type = "float"
min = 0
max = 1
step = 0.25
default = 0.5

[settings.mode]
type = "enum"
choices = ["off", "low", "high"]
default = "low"

[settings.name]
type = "string"
default = "a\"b"

[settings.jump]
type = "key_binding"
default = "gamepad:south,key:z"
"#;

    fn err(t: &str) -> String {
        parse(t).expect_err("must fail").to_string()
    }

    #[test]
    fn parses_every_type() {
        let s = parse(GOOD).unwrap();
        assert_eq!(s.len(), 6);
        let by = |k: &str| s.iter().find(|x| x.key == k).unwrap();
        assert_eq!(by("fast_text").default, Value::Bool(true));
        assert_eq!(
            by("scale").kind,
            SettingKind::Int {
                min: 1,
                max: 9,
                step: 2
            }
        );
        assert_eq!(by("gain").default, serde_json::json!(0.5));
        assert_eq!(by("mode").default, "low");
        assert_eq!(by("jump").default, "gamepad:south,key:z");
        assert_eq!(by("fast_text").label, "Fast text");
    }

    #[test]
    fn runtime_settings_sections_include_the_right_guests() {
        let settings = runtime_settings();
        assert!(settings.iter().all(|s| key_ok(&s.key)));
        let total = settings.len() + touch_pad_settings().len() + input_settings().len();
        assert_eq!(switch_section(Vec::new()).runtime.len(), total);
        assert_eq!(section(Vec::new()).runtime.len(), total - SWITCH_ONLY.len());
    }

    #[test]
    fn places_put_relift_settings_on_the_games_pages() {
        let relift = runtime_settings();
        let toml = "[places.\"video.frame_pacing\"]\npage = \"Debug\"\nsection = \"Developer\"\norder = 300\n[places.video.weak_laptop]\npage = \"Debug\"\nlabel = \"Weak laptop\"\n";
        let mut p = parse_places(toml, &relift).expect("places");
        p.sort_by(|a, b| a.key.cmp(&b.key));
        assert_eq!(p.len(), 2);
        assert_eq!(
            p[0],
            Place {
                key: "video.frame_pacing".into(),
                page: "Debug".into(),
                section: "Developer".into(),
                order: 300,
                label: String::new(),
                description: String::new(),
                choice_labels: Vec::new()
            }
        );
        assert_eq!(p[1].key, "video.weak_laptop");
        assert_eq!(p[1].section, "");
        assert_eq!(p[1].label, "Weak laptop");
        let c = places_c(&p);
        assert!(
            c.contains(
                "rl_settings_place(\"video.frame_pacing\", \"Debug\", \"Developer\", 300, \"\", \"\");"
            ),
            "{c}"
        );
        assert!(
            c.contains("rl_settings_place(\"video.weak_laptop\", \"Debug\", \"\", 0, \"Weak laptop\", \"\");"),
            "{c}"
        );
        assert!(
            parse_places(
                "[places.\"video.frame_pacing\"]\npage = \"Debug\"\nlabel = 3\n",
                &relift
            )
            .is_err()
        );
        assert!(places_c(&[]).is_empty());
        let p = parse_places(
            "[places.\"video.present_mode\"]\npage = \"Graphics\"\nchoice_labels = [\"Auto\", \"\", \"\", \"\", \"\", \"Off\"]\n",
            &relift,
        )
        .expect("labels");
        assert_eq!(p[0].choice_labels[0], "Auto");
        let c = places_c(&p);
        assert!(
            c.contains("static const char *const labels[] = { \"Auto\", \"\", \"\", \"\", \"\", \"Off\" }; rl_settings_place_choice_labels(\"video.present_mode\", labels, 6);"),
            "{c}"
        );
        let e = parse_places(
            "[places.\"video.present_mode\"]\npage = \"Graphics\"\nchoice_labels = [\"Auto\"]\n",
            &relift,
        )
        .expect_err("count");
        assert!(e.to_string().contains("has 6 choices"), "{e}");
        let e = parse_places("[places.nope]\npage = \"Debug\"\n", &relift).expect_err("unknown");
        assert!(
            e.to_string().contains("relift has no setting \"nope\""),
            "{e}"
        );
        let e = parse_places(
            "[places.\"video.frame_pacing\"]\npage = \"Debug\"\norder = \"x\"\n",
            &relift,
        )
        .expect_err("type");
        assert!(e.to_string().contains("needs page"), "{e}");
    }

    #[test]
    fn only_switch_games_list_the_console_mode() {
        let keys = |s: relift_info::Settings| -> Vec<String> {
            s.runtime.into_iter().map(|r| r.key).collect()
        };
        let switch = keys(switch_section(Vec::new()));
        let other = keys(section(Vec::new()));
        for k in SWITCH_ONLY {
            assert!(switch.iter().any(|s| s == k), "{k}");
            assert!(!other.iter().any(|s| s == k), "{k}");
        }
        assert!(other.iter().any(|s| s == "gpu.clock_floor"));
        assert!(other.iter().any(|s| s == "video.render_resolution"));
        let render = runtime_settings()
            .into_iter()
            .find(|s| s.key == "video.render_resolution")
            .unwrap();
        assert_eq!(render.default, Value::from(0));
    }

    #[test]
    fn touch_pad_settings_match_the_runtime_declarations() {
        let rt = Path::new(env!("CARGO_MANIFEST_DIR")).join("../runtime");
        let c = std::fs::read_to_string(rt.join("core/touchpad.c")).unwrap();
        let declared: Vec<String> = c
            .split(".key = \"")
            .skip(1)
            .map(|r| r.split('"').next().unwrap().to_string())
            .collect();
        let listed: Vec<String> = touch_pad_settings().into_iter().map(|s| s.key).collect();
        assert_eq!(declared, listed);
        for (s, label) in
            touch_pad_settings()
                .iter()
                .zip(["Show", "Opacity", "Button size", "Vibrate on press"])
        {
            assert!(c.contains(&format!(".label = \"{label}\"")), "{}", s.key);
            assert!(
                c.contains(&format!(".description = \"{}\"", s.description)),
                "{}",
                s.key
            );
        }
    }

    #[test]
    fn input_settings_match_the_runtime_declarations() {
        let rt = Path::new(env!("CARGO_MANIFEST_DIR")).join("../runtime/core");
        let c = std::fs::read_to_string(rt.join("mouse.c")).unwrap()
            + &std::fs::read_to_string(rt.join("input.c")).unwrap();
        let declared: Vec<String> = c
            .split(".key = \"")
            .skip(1)
            .map(|r| r.split('"').next().unwrap().to_string())
            .collect();
        let listed = input_settings();
        assert_eq!(
            declared,
            listed.iter().map(|s| s.key.clone()).collect::<Vec<_>>()
        );
        for s in &listed {
            assert!(
                c.contains(&format!(".label = \"{}\"", s.label)),
                "{}",
                s.key
            );
        }
    }

    #[test]
    fn no_settings_table_is_no_settings() {
        assert!(parse("[game]\nguest = \"switch\"\n").unwrap().is_empty());
    }

    #[test]
    fn rejects_bad_declarations() {
        let cases = [
            ("[settings.A]\ntype = \"bool\"", "lowercase"),
            ("[settings.a]\n", "no type"),
            ("[settings.a]\ntype = \"blob\"", "is not bool"),
            (
                "[settings.a]\ntype = \"bool\"\ndefault = 1",
                "true or false",
            ),
            ("[settings.a]\ntype = \"int\"\nmin = 1", "needs min and max"),
            ("[settings.a]\ntype = \"int\"\nmin = 5\nmax = 1", "empty"),
            (
                "[settings.a]\ntype = \"int\"\nmin = 1\nmax = 5\ndefault = 6",
                "outside",
            ),
            (
                "[settings.a]\ntype = \"int\"\nmin = 1\nmax = 9\nstep = 2\ndefault = 2",
                "not on the step",
            ),
            (
                "[settings.a]\ntype = \"float\"\nmin = 0\nmax = 1\ndefault = 2.0",
                "outside",
            ),
            ("[settings.a]\ntype = \"enum\"", "list of choices"),
            ("[settings.a]\ntype = \"enum\"\nchoices = []", "not empty"),
            (
                "[settings.a]\ntype = \"enum\"\nchoices = [\"x\", \"x\"]",
                "not repeated",
            ),
            (
                "[settings.a]\ntype = \"enum\"\nchoices = [\"x\"]\ndefault = \"y\"",
                "not one of",
            ),
            (
                "[settings.a]\ntype = \"key_binding\"\ndefault = \"p1:a\"",
                "list of host inputs",
            ),
            (
                "[settings.\"bind.p1.a\"]\ntype = \"key_binding\"",
                "belong to the input ports",
            ),
            (
                "[settings.a]\ntype = \"bool\"\nlabl = \"x\"",
                "unknown field labl",
            ),
            (
                "[settings.a]\ntype = \"bool\"\napply = \"now\"",
                "apply must be \"start\" or \"live\"",
            ),
            ("[settings]\na = 1", "must be a table"),
            ("settings = 1", "table of settings"),
        ];
        for (t, want) in cases {
            let e = err(t);
            assert!(e.contains(want), "{t:?}: {e}");
        }
    }

    #[test]
    fn generated_c_declares_every_setting() {
        let c = generate_c(&parse(GOOD).unwrap());
        for want in [
            ".key = \"fast_text\", .type = RL_SETTING_BOOL",
            ".def_int = 3, .min_int = 1, .max_int = 9, .step_int = 2",
            ".def_float = 0.5, .min_float = 0.0, .max_float = 1.0, .step_float = 0.25",
            ".def_int = 1, .choices = rl_game_choices_3, .nchoices = 3",
            ".def_str = \"a\\\"b\"",
            ".def_str = \"gamepad:south,key:z\"",
            "rl_settings_declare(rl_game_settings, 6)",
            "__attribute__((constructor))",
        ] {
            assert!(c.contains(want), "{want} not in\n{c}");
        }
        assert!(generate_c(&[]).contains("rl_settings_declare(rl_game_settings, 0)"));
    }

    #[test]
    fn finds_reads_and_skips_comments_and_strings() {
        let src = "int a = relift_setting_int(\"scale\");\n// relift_setting_bool(\"no\")\n/* relift_setting_bool(\"no2\") */\nconst char *s = \"relift_setting_bool(\\\"no3\\\")\";\nbool b = relift_setting_bool (\"fast_text\");\nbool c = relift_setting_bool(key);\n";
        let r = reads_in(src);
        assert_eq!(r.len(), 3);
        assert_eq!(r[0].key.as_deref(), Some("scale"));
        assert_eq!(r[0].line, 1);
        assert_eq!(r[1].key.as_deref(), Some("fast_text"));
        assert_eq!(r[1].line, 5);
        assert_eq!(r[2].key, None);
    }

    #[test]
    fn a_misspelled_or_mistyped_key_is_an_error() {
        let s = parse(GOOD).unwrap();
        let ok = "relift_setting_bool(\"fast_text\"); relift_setting_int(\"scale\");";
        assert!(check_source("a.c", ok, &s).is_empty());
        let e = check_source("a.c", "x = relift_setting_bool(\"fast_txt\");", &s);
        assert_eq!(e.len(), 1);
        assert!(e[0].starts_with("a.c:1:") && e[0].contains("did you mean \"fast_text\""));
        let e = check_source("a.c", "x = relift_setting_int(\"fast_text\");", &s);
        assert!(e[0].contains("declares as bool"));
        let e = check_source("a.c", "x = relift_setting_int(k);", &s);
        assert!(e[0].contains("string literal"));
        let e = check_source("a.c", "x = relift_setting_bool(\"zzzzzzzz\");", &s);
        assert!(!e[0].contains("did you mean"));
    }

    #[test]
    fn a_mod_reads_relifts_settings_by_key_type_and_choice() {
        let game = parse(GOOD).unwrap();
        let relift = switch_section(Vec::new()).runtime;
        let ok = "relift_setting_int(\"video.frame_cap\"); relift_setting_is(\"input.mouse.mode\", \"stick\"); relift_setting_is(\"mode\", \"high\");";
        assert!(check_source_with("a.c", ok, &game, &relift).is_empty());
        let e = check_source("a.c", "relift_setting_int(\"video.frame_cap\");", &game);
        assert!(e[0].contains("which relift.toml does not declare"), "{e:?}");
        let e = check_source_with(
            "a.c",
            "relift_setting_bool(\"video.frame_cap\");",
            &game,
            &relift,
        );
        assert!(e[0].ends_with("which relift declares as int"), "{e:?}");
        let e = check_source_with(
            "a.c",
            "relift_setting_int(\"video.frame_cp\");",
            &game,
            &relift,
        );
        assert!(
            e[0].contains(
                "neither relift.toml nor relift declares; did you mean \"video.frame_cap\"?"
            ),
            "{e:?}"
        );
        let e = check_source_with(
            "a.c",
            "relift_setting_is(\"mode\", \"max\");",
            &game,
            &relift,
        );
        assert!(
            e[0].contains("\"max\" is not a choice of \"mode\" (off, low, high)"),
            "{e:?}"
        );
        let e = check_source_with("a.c", "relift_setting_is(\"mode\", name);", &game, &relift);
        assert!(e[0].contains("needs a string literal choice"), "{e:?}");
        let e = check_source_with(
            "a.c",
            "relift_setting_is(\"scale\", \"x\");",
            &game,
            &relift,
        );
        assert!(e[0].contains("declares as int"), "{e:?}");
    }

    #[test]
    fn defaults_set_relifts_settings_for_the_game() {
        let relift = switch_section(Vec::new()).runtime;
        let t = format!(
            "{GOOD}\n[defaults]\n\"input.mouse.mode\" = \"stick\"\nvideo.frame_cap = 120\n\n[defaults.input.mouse]\nsensitivity = 1.5\ncapture = false\n"
        );
        let d = parse_defaults(&t, &relift).unwrap();
        assert_eq!(
            d,
            [
                ("input.mouse.capture".to_string(), "false".to_string()),
                ("input.mouse.mode".into(), "stick".into()),
                ("input.mouse.sensitivity".into(), "1.5".into()),
                ("video.frame_cap".into(), "120".into()),
            ]
        );
        let c = defaults_c(&d);
        assert!(c.contains("\"input.mouse.mode\", \"stick\","), "{c}");
        assert!(
            c.contains("rl_settings_game_defaults(rl_game_defaults, 4)"),
            "{c}"
        );
        assert!(defaults_c(&[]).is_empty());
        assert!(parse_defaults(GOOD, &relift).unwrap().is_empty());
        let bad = |extra: &str, want: &str| {
            let e = parse_defaults(&format!("{GOOD}\n{extra}"), &relift)
                .expect_err("refused")
                .to_string();
            assert!(e.contains(want), "{extra}: {e}");
        };
        bad("[defaults]\nfast_text = false", "is a game setting");
        bad(
            "[defaults]\n\"video.frame_cp\" = 60",
            "did you mean \"video.frame_cap\"",
        );
        bad(
            "[defaults]\n\"video.frame_cap\" = 10",
            "10 is outside 20..480",
        );
        bad(
            "[defaults]\n\"video.frame_cap\" = \"fast\"",
            "the value is not a int",
        );
        bad(
            "[defaults]\n\"input.mouse.mode\" = \"wheel\"",
            "is not one of off, stick, delta",
        );
        bad(
            "[defaults]\n\"input.mouse.sensitivity\" = 0.15",
            "not on its step",
        );
        let e = parse_defaults("defaults = 1\n", &relift).expect_err("not a table");
        assert!(e.to_string().contains("defaults must be a table"), "{e}");
    }

    #[test]
    fn defaults_accept_valid_menu_chords_but_reject_malformed_chords() {
        let settings = switch_section(Vec::new()).runtime;
        let binding = "gamepad:back&gamepad:start@1s";
        let valid = format!("{GOOD}\n[defaults.input]\nmenu = {binding:?}\n");
        assert_eq!(
            parse_defaults(&valid, &settings).unwrap(),
            [("input.menu".to_string(), binding.to_string())]
        );
        let invalid = format!("{GOOD}\n[defaults.input]\nmenu = \"gamepad:back&\"\n");
        assert!(
            parse_defaults(&invalid, &settings)
                .unwrap_err()
                .to_string()
                .contains("defaults.input.menu")
        );
    }

    #[test]
    fn defaults_reject_nine_binding_alternatives() {
        let settings = switch_section(Vec::new()).runtime;
        let eight = "key:a,key:b,key:c,key:d,key:e,key:f,key:g,key:h";
        let valid = format!("{GOOD}\n[defaults.input]\nmenu = {eight:?}\n");
        assert_eq!(
            parse_defaults(&valid, &settings).unwrap(),
            [("input.menu".to_string(), eight.to_string())]
        );
        let nine = format!("{eight},key:i");
        let invalid = format!("{GOOD}\n[defaults.input]\nmenu = {nine:?}\n");
        let err =
            parse_defaults(&invalid, &settings).expect_err("nine alternatives must be rejected");
        assert!(err.to_string().contains("defaults.input.menu"), "{err}");
    }

    #[test]
    fn check_dir_walks_the_overrides_folder() {
        let root = std::env::temp_dir().join(format!("relift-gs-{}", std::process::id()));
        let sub = root.join("deep");
        std::fs::create_dir_all(&sub).unwrap();
        relift_cache::write_if_changed(
            &root.join("a.c"),
            "relift_setting_bool(\"fast_text\");".as_bytes(),
        )
        .unwrap();
        relift_cache::write_if_changed(
            &sub.join("b.cpp"),
            "relift_setting_bool(\"fast_tex\");".as_bytes(),
        )
        .unwrap();
        relift_cache::write_if_changed(
            &sub.join("note.txt"),
            "relift_setting_bool(\"zz\");".as_bytes(),
        )
        .unwrap();
        let s = parse(GOOD).unwrap();
        let e = check_dir(&root, &s).expect_err("misspelled").to_string();
        assert!(e.contains("b.cpp:1") && !e.contains("note.txt") && !e.contains("a.c:"));
        std::fs::remove_file(sub.join("b.cpp")).unwrap();
        assert!(check_dir(&root, &s).is_ok());
        assert!(check_dir(&root.join("missing"), &s).is_ok());
        std::fs::remove_dir_all(&root).unwrap();
    }
}
