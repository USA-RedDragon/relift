use std::path::PathBuf;

use relift_input::{
    Bindings, SwitchLayout, native_c_file, native_ports, switch_player, touchpad_port,
};

fn runtime(path: &str) -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR"))
        .join("../../runtime/guests")
        .join(path)
}

fn check_file(path: &str, want: String) {
    let p = runtime(path);
    if std::env::var_os("RELIFT_BLESS").is_some() {
        relift_cache::write_if_changed(&p, want.as_bytes()).unwrap();
    }
    let have = std::fs::read_to_string(&p).unwrap_or_default();
    assert_eq!(
        have, want,
        "{path} is stale; run RELIFT_BLESS=1 cargo test -p relift-input"
    );
}

#[test]
fn switch_has_eight_players_and_touch() {
    let s = native_ports("switch").unwrap();
    let ids: Vec<&str> = s.ports().iter().map(|p| p.id.as_str()).collect();
    assert_eq!(
        ids,
        ["p1", "p2", "p3", "p4", "p5", "p6", "p7", "p8", "touch"]
    );
    let p = s.port("p3").unwrap();
    assert_eq!(p.kind, "Switch Pro Controller");
    assert_eq!(p.controls.len(), 21);
    assert_eq!(
        Bindings::defaults(&s).get("p1", "home").unwrap()[1].to_string(),
        "key:f1"
    );
    assert_eq!(
        Bindings::defaults(&s).get("p8", "a").unwrap()[0].to_string(),
        "gamepad:east"
    );
    assert_eq!(s.port("touch").unwrap().controls[0].id, "press");
}

#[test]
fn only_switch_player_one_binds_the_keyboard() {
    let s = native_ports("switch").unwrap();
    let b = Bindings::defaults(&s);
    let list = |port: &str, control: &str| -> Vec<String> {
        b.get(port, control)
            .unwrap()
            .iter()
            .map(|i| i.to_string())
            .collect()
    };
    assert_eq!(list("p1", "a"), ["gamepad:east", "key:l", "key:space"]);
    assert_eq!(
        list("p1", "lstick_x"),
        ["gamepad:left_x", "key:d+", "key:a-"]
    );
    assert_eq!(list("p2", "a"), ["gamepad:east"]);
    assert_eq!(list("p8", "lstick_y"), ["gamepad:left_y"]);
}

#[test]
fn only_switch_player_one_binds_the_mouse_to_the_right_stick() {
    let s = native_ports("switch").unwrap();
    let b = Bindings::defaults(&s);
    let list = |port: &str, control: &str| -> Vec<String> {
        b.get(port, control)
            .unwrap()
            .iter()
            .map(|i| i.to_string())
            .collect()
    };
    assert_eq!(list("p1", "rstick_x"), ["gamepad:right_x", "mouse:look_x"]);
    assert_eq!(list("p1", "rstick_y"), ["gamepad:right_y", "mouse:look_y"]);
    assert_eq!(list("p2", "rstick_x"), ["gamepad:right_x"]);
}

#[test]
fn joy_con_layouts_are_subsets() {
    let pair = switch_player(1, SwitchLayout::JoyConPair);
    let left = switch_player(1, SwitchLayout::JoyConLeft);
    let right = switch_player(2, SwitchLayout::JoyConRight);
    assert_eq!(pair.controls.len(), 21);
    assert_eq!(left.controls.len(), 10);
    assert_eq!(right.controls.len(), 11);
    assert!(left.control("dpad_up").is_some() && left.control("a").is_none());
    assert!(right.control("a").is_some() && right.control("dpad_up").is_none());
    assert_eq!(right.id, "p2");
}

#[test]
fn handhelds_have_one_pad() {
    for (platform, controls, ports) in [("gb", 8, 1), ("gbc", 8, 1), ("gba", 10, 1), ("nds", 14, 2)]
    {
        let s = native_ports(platform).unwrap();
        assert_eq!(s.ports().len(), ports, "{platform}");
        assert_eq!(s.ports()[0].controls.len(), controls, "{platform}");
    }
    assert_eq!(native_ports("nds").unwrap().ports()[1].id, "touch");
    let ctr = native_ports("3ds").unwrap();
    assert_eq!(ctr.ports().len(), 2);
    assert_eq!(ctr.ports()[0].controls.len(), 18);
    assert_eq!(ctr.ports()[1].id, "touch");
    for (platform, controls) in [("sms", 8), ("gg", 7)] {
        let s = native_ports(platform).unwrap();
        assert_eq!(s.ports().len(), 1, "{platform}");
        assert_eq!(s.ports()[0].controls.len(), controls, "{platform}");
    }
    let sg = native_ports("sg1000").unwrap();
    assert_eq!(sg.ports().len(), 2);
    assert_eq!(sg.ports()[0].id, "p1");
    assert_eq!(sg.ports()[0].controls.len(), 7);
    assert_eq!(sg.ports()[1].id, "p2");
    assert_eq!(sg.ports()[1].controls.len(), 6);
    let ngp = native_ports("ngp").unwrap();
    assert_eq!(ngp.ports().len(), 1);
    assert_eq!(ngp.ports()[0].controls.len(), 8);
    let cv = native_ports("cv").unwrap();
    assert_eq!(cv.ports().len(), 1);
    let ids: Vec<&str> = cv.ports()[0]
        .controls
        .iter()
        .map(|c| c.id.as_str())
        .collect();
    for want in [
        "fire", "fire2", "up", "down", "left", "right", "k0", "k1", "k2", "k3", "k4", "k5", "k6",
        "k7", "k8", "k9", "kstar", "kpound",
    ] {
        assert!(ids.contains(&want), "{want}");
    }
    assert_eq!(ids.len(), 18);
    assert!(touchpad_port("cv").is_none());
    assert!(native_ports("ps1").is_err());
}

#[test]
fn the_msx1_has_two_joysticks_and_the_88_key_matrix() {
    let s = native_ports("msx1").unwrap();
    let ids: Vec<&str> = s.ports().iter().map(|p| p.id.as_str()).collect();
    assert_eq!(ids, ["p1", "p2", "keyboard"]);
    for port in ["p1", "p2"] {
        let p = s.port(port).unwrap();
        let c: Vec<&str> = p.controls.iter().map(|c| c.id.as_str()).collect();
        assert_eq!(c, ["up", "down", "left", "right", "a", "b"], "{port}");
    }
    let kb = s.port("keyboard").unwrap();
    assert_eq!(kb.controls.len(), 88);
    let ids: Vec<&str> = kb.controls.iter().map(|c| c.id.as_str()).collect();
    let at = |name: &str| ids.iter().position(|i| *i == name).unwrap();
    assert_eq!((at("0"), at("a"), at("z")), (0, 22, 47));
    assert_eq!((at("shift"), at("ctrl"), at("graph")), (48, 49, 50));
    assert_eq!(
        (at("caps"), at("code"), at("f1"), at("f5")),
        (51, 52, 53, 57)
    );
    assert_eq!(
        (at("esc"), at("tab"), at("stop"), at("bs")),
        (58, 59, 60, 61)
    );
    assert_eq!((at("select"), at("return"), at("space")), (62, 63, 64));
    assert_eq!((at("home"), at("ins"), at("del")), (65, 66, 67));
    assert_eq!(
        (at("left"), at("up"), at("down"), at("right")),
        (68, 69, 70, 71)
    );
    assert_eq!((at("kp_multiply"), at("kp_period")), (72, 87));
    let b = Bindings::defaults(&s);
    assert_eq!(b.get("keyboard", "space").unwrap().len(), 2);
    assert_eq!(b.get("keyboard", "esc").unwrap().len(), 2);
    assert_eq!(b.get("keyboard", "f1").unwrap()[0].to_string(), "key:f1");
    assert_eq!(b.get("keyboard", "f5").unwrap()[0].to_string(), "key:f5");
    assert_eq!(
        b.get("keyboard", "home").unwrap()[0].to_string(),
        "key:home"
    );
}

#[test]
fn the_psp_has_one_pad_with_a_stick() {
    let s = native_ports("psp").unwrap();
    assert_eq!(s.ports().len(), 1);
    let p = s.port("p1").unwrap();
    assert_eq!(p.controls.len(), 14);
}

#[test]
fn genesis_pads_follow_the_controller_bit_order() {
    let pads = native_ports("genesis").unwrap();
    assert_eq!(pads.ports().len(), 2);
    for pad in pads.ports() {
        let ids: Vec<_> = pad.controls.iter().map(|c| c.id.as_str()).collect();
        assert_eq!(
            ids,
            [
                "up", "down", "left", "right", "a", "b", "c", "start", "x", "y", "z", "mode"
            ]
        );
    }
    let bindings = Bindings::defaults(&pads);
    assert_eq!(bindings.get("p1", "b").unwrap()[1].to_string(), "key:x");
    assert_eq!(
        bindings.get("p2", "b").unwrap()[0].to_string(),
        "gamepad2:south"
    );
}

#[test]
fn supervision_face_buttons_follow_the_pad_without_replacing_saved_bindings() {
    let ports = native_ports("supervision").unwrap();
    let mut bindings = Bindings::defaults(&ports);
    for (id, button, key, saved) in [
        ("a", "gamepad:east", "key:x", "gamepad:south"),
        ("b", "gamepad:south", "key:z", "gamepad:west"),
    ] {
        let defaults = bindings.get("pad", id).unwrap();
        assert_eq!(defaults[0].to_string(), button);
        assert_eq!(defaults[1].to_string(), key);
        assert!(
            bindings
                .apply_setting(&ports, &format!("bind.pad.{id}"), saved)
                .unwrap()
        );
        let inputs = bindings.get("pad", id).unwrap();
        assert_eq!(inputs.len(), 1);
        assert_eq!(inputs[0].to_string(), saved);
    }
}

#[test]
fn cartridge_joypads_match_the_runtime_bindings() {
    for (guest, kind, source) in [
        (
            "supervision",
            "Supervision joypad",
            include_str!("../../../runtime/guests/supervision/ports.c"),
        ),
        (
            "pce",
            "PC Engine joypad",
            include_str!("../../../runtime/guests/pce/run/pcemain.c"),
        ),
    ] {
        let set = native_ports(guest).unwrap();
        let [pad] = set.ports() else {
            panic!("{guest}: expected one joypad")
        };
        assert_eq!(pad.id, "pad");
        assert_eq!(pad.kind, kind);
        let rows: Vec<_> = source
            .split_once("static const rl_control_decl g_pad[] = {")
            .unwrap()
            .1
            .split_once("};")
            .unwrap()
            .0
            .lines()
            .map(str::trim)
            .filter(|s| !s.is_empty())
            .collect();
        assert_eq!(rows.len(), pad.controls.len());
        for (control, row) in pad.controls.iter().zip(rows) {
            let defaults = control
                .defaults
                .iter()
                .map(ToString::to_string)
                .collect::<Vec<_>>()
                .join(",");
            assert_eq!(
                row,
                format!(
                    "{{\"{}\", RL_CONTROL_BUTTON, \"{defaults}\", \"{}\"}},",
                    control.id,
                    control.label.as_deref().unwrap()
                )
            );
        }
    }
}

#[test]
fn orbis_controllers_expose_the_local_pad() {
    use relift_input::ControlKind::{Axis, Button, Trigger};
    for (guest, name) in [("orbis", "DualShock 4"), ("ps5", "DualSense")] {
        let ports = native_ports(guest).unwrap();
        assert_eq!(ports.ports().len(), 1, "expected one local pad for {guest}");
        let pad = ports.port("p1").unwrap();
        assert_eq!(pad.kind, name);
        let expected = [
            ("cross", Button),
            ("circle", Button),
            ("square", Button),
            ("triangle", Button),
            ("l1", Button),
            ("r1", Button),
            ("l2", Trigger),
            ("r2", Trigger),
            ("l3", Button),
            ("r3", Button),
            ("options", Button),
            ("dpad_up", Button),
            ("dpad_right", Button),
            ("dpad_down", Button),
            ("dpad_left", Button),
            ("left_x", Axis),
            ("left_y", Axis),
            ("right_x", Axis),
            ("right_y", Axis),
            ("touchpad", Button),
        ];
        assert_eq!(pad.controls.len(), expected.len());
        for (control, want) in pad.controls.iter().zip(expected) {
            assert_eq!((control.id.as_str(), control.kind), want);
            assert!(!control.defaults.is_empty());
        }
    }
}

#[test]
fn java_has_no_native_controls() {
    assert!(native_ports("java").unwrap().ports().is_empty());
    assert!(native_ports("unknown-guest").is_err());
}

#[test]
fn the_vita_has_one_pad_with_two_sticks_and_touch() {
    let s = native_ports("vita").unwrap();
    let ids: Vec<&str> = s.ports().iter().map(|p| p.id.as_str()).collect();
    assert_eq!(ids, ["p1", "touch"]);
    assert_eq!(s.port("p1").unwrap().controls.len(), 16);
}

#[test]
fn the_n64_has_one_controller_with_a_stick_and_c_buttons() {
    let s = native_ports("n64").unwrap();
    assert_eq!(s.ports().len(), 1);
    let p = s.port("p1").unwrap();
    assert_eq!(p.kind, "Nintendo 64 controller");
    let controls: Vec<_> = p
        .controls
        .iter()
        .map(|control| control.id.as_str())
        .collect();
    assert_eq!(
        controls,
        [
            "a", "b", "z", "start", "l", "r", "up", "down", "left", "right", "c_up", "c_down",
            "c_left", "c_right", "stick_x", "stick_y",
        ]
    );
    let b = Bindings::defaults(&s);
    assert_eq!(
        b.get("p1", "c_up").unwrap()[0].to_string(),
        "gamepad:right_y+"
    );
    assert_eq!(b.get("p1", "stick_x").unwrap().len(), 3);
}

#[test]
fn the_ps3_has_seven_dualshock_3_ports_with_the_keyboard_on_the_first() {
    let s = native_ports("ps3").unwrap();
    assert_eq!(s.ports().len(), 7);
    for p in s.ports() {
        assert_eq!(p.controls.len(), 20, "{}", p.id);
    }
    let b = Bindings::defaults(&s);
    assert_eq!(b.get("p1", "cross").unwrap().len(), 2);
    assert_eq!(b.get("p2", "cross").unwrap().len(), 1);
    assert_eq!(
        b.get("p1", "l2").unwrap()[0].to_string(),
        "gamepad:left_trigger"
    );
}

#[test]
fn touch_mirrors_the_first_pad_even_when_it_is_not_called_p1() {
    for platform in [
        "supervision",
        "pce",
        "gb",
        "gbc",
        "gba",
        "nds",
        "switch",
        "3ds",
        "ngp",
        "sms",
        "gg",
        "sg1000",
        "msx1",
        "genesis",
        "psp",
        "vita",
        "orbis",
        "ps5",
        "ps3",
        "n64",
    ] {
        let set = native_ports(platform).unwrap();
        let pad = &set.ports()[0];
        let mirror = touchpad_port(platform).unwrap_or_else(|| panic!("{platform}"));
        let mut slots = std::collections::HashSet::new();
        for c in &pad.controls {
            if matches!(c.id.as_str(), "home" | "reset" | "power") {
                assert!(mirror.control(&c.id).is_none());
                continue;
            }
            let t = mirror.control(&c.id).unwrap();
            assert_eq!(c.kind, t.kind);
            assert_eq!(c.label, t.label);
            assert_eq!(t.defaults.len(), 1);
            let binding = t.defaults[0].to_string();
            assert!(binding.starts_with("touch:"));
            assert!(slots.insert(binding), "{platform} {}", t.id);
        }
    }
    for platform in ["cv", "java", "unknown"] {
        assert!(touchpad_port(platform).is_none());
    }
}

#[test]
fn generated_c_files_are_current() {
    check_file(
        "genesis/run/ports_gen.c",
        native_c_file("genesis", "md_ports").unwrap(),
    );
    check_file(
        "n64/ports_gen.c",
        native_c_file("n64", "rl_n64_ports").unwrap(),
    );
    check_file(
        "switch/ports_gen.c",
        native_c_file("switch", "rl_switch_ports").unwrap(),
    );
    let mut gb = String::new();
    for (platform, symbol) in [("gb", "rl_gb_ports"), ("gbc", "rl_gbc_ports")] {
        let f = native_c_file(platform, symbol).unwrap();
        if gb.is_empty() {
            gb.push_str(&f);
        } else {
            gb.push('\n');
            gb.push_str(f.split_once("#include <relift/ports.h>\n\n").unwrap().1);
        }
    }
    check_file("gb/ports_gen.c", gb);
    check_file(
        "gba/ports_gen.c",
        native_c_file("gba", "rl_gba_ports").unwrap(),
    );
    check_file(
        "nds/run/ports_gen.c",
        native_c_file("nds", "rl_nds_ports").unwrap(),
    );
    check_file(
        "3ds/ports_gen.c",
        native_c_file("3ds", "rl_3ds_ports").unwrap(),
    );
    check_file(
        "ps3/ports_gen.c",
        native_c_file("ps3", "rl_ps3_ports").unwrap(),
    );
    check_file(
        "psp/ports_gen.c",
        native_c_file("psp", "rl_psp_ports").unwrap(),
    );
    check_file(
        "vita/ports_gen.c",
        native_c_file("vita", "rl_vita_ports").unwrap(),
    );
    let mut sms = String::new();
    for (platform, symbol) in [
        ("sms", "rl_sms_ports"),
        ("gg", "rl_gg_ports"),
        ("sg1000", "rl_sg1000_ports"),
        ("cv", "rl_cv_ports"),
        ("msx1", "rl_msx1_ports"),
    ] {
        let f = native_c_file(platform, symbol).unwrap();
        if sms.is_empty() {
            sms.push_str(&f);
        } else {
            sms.push('\n');
            sms.push_str(f.split_once("#include <relift/ports.h>\n\n").unwrap().1);
        }
    }
    check_file("sms/ports_gen.c", sms);
    check_file(
        "ngp/run/ports_gen.c",
        native_c_file("ngp", "rl_ngp_ports").unwrap(),
    );
}
