use relift_flash_formats::census::{Reach, census};
use relift_flash_formats::{Compression, Owner, parse, signature};
use swf::avm1::types::{Action, Value};
use swf::avm2::types::{AbcFile, ConstantPool, Index, Method, MethodBody, MethodFlags, Script};
use swf::{
    ButtonAction, ButtonActionCondition, ClipAction, ClipActions, ClipEventFlag, DoAbc2,
    DoAbc2Flag, FileAttributes, Fixed8, Header, PlaceObject, PlaceObjectAction, Rectangle, Sprite,
    SwfStr, Tag, Twips,
};

fn header(version: u8, compression: swf::Compression, frames: u16) -> Header {
    Header {
        compression,
        version,
        stage_size: Rectangle {
            x_min: Twips::ZERO,
            x_max: Twips::from_pixels(550.0),
            y_min: Twips::ZERO,
            y_max: Twips::from_pixels(400.0),
        },
        frame_rate: Fixed8::from_f64(24.0),
        num_frames: frames,
    }
}

fn write(header: &Header, tags: &[Tag<'_>]) -> Vec<u8> {
    let mut out = Vec::new();
    swf::write_swf(header, tags, &mut out).unwrap();
    out
}

fn actions(list: &[Action<'_>]) -> Vec<u8> {
    let mut out = Vec::new();
    let mut w = swf::avm1::write::Writer::new(&mut out);
    for a in list {
        w.write_action(a).unwrap();
    }
    w.write_action(&Action::End).unwrap();
    out
}

fn push_str(s: &'static str) -> Vec<u8> {
    let mut out = Vec::new();
    let mut w = swf::avm1::write::Writer::new(&mut out);
    w.write_push(&[Value::Str(SwfStr::from_utf8_str(s))])
        .unwrap();
    out
}

fn abc(strings: &[&str]) -> Vec<u8> {
    let file = AbcFile {
        major_version: 46,
        minor_version: 16,
        constant_pool: ConstantPool {
            ints: vec![],
            uints: vec![],
            doubles: vec![],
            strings: strings.iter().map(|s| s.as_bytes().to_vec()).collect(),
            namespaces: vec![],
            namespace_sets: vec![],
            multinames: vec![],
        },
        methods: vec![Method {
            name: Index::new(0),
            params: vec![],
            return_type: Index::new(0),
            flags: MethodFlags::empty(),
            body: None,
        }],
        metadata: vec![],
        instances: vec![],
        classes: vec![],
        scripts: vec![Script {
            init_method: Index::new(0),
            traits: vec![],
        }],
        method_bodies: vec![MethodBody {
            method: Index::new(0),
            max_stack: 1,
            num_locals: 1,
            init_scope_depth: 0,
            max_scope_depth: 1,
            code: vec![0xd0, 0x30, 0x47],
            exceptions: vec![],
            traits: vec![],
        }],
    };
    let mut out = Vec::new();
    swf::avm2::write::Writer::new(&mut out).write(file).unwrap();
    out
}

#[test]
fn as3_movie_with_an_embedded_child() {
    let child = write(
        &header(10, swf::Compression::None, 1),
        &[
            Tag::FileAttributes(FileAttributes::IS_ACTION_SCRIPT_3),
            Tag::DoAbc(&abc(&[])),
            Tag::ShowFrame,
        ],
    );
    assert_eq!(signature(&child), Some(Compression::None));
    let code = abc(&["Main", "Loader", "loadBytes"]);
    let bytes = write(
        &header(10, swf::Compression::Zlib, 2),
        &[
            Tag::FileAttributes(FileAttributes::IS_ACTION_SCRIPT_3),
            Tag::DefineBinaryData(swf::DefineBinaryData {
                id: 7,
                data: &child,
            }),
            Tag::ShowFrame,
            Tag::DoAbc2(DoAbc2 {
                flags: DoAbc2Flag::LAZY_INITIALIZE,
                name: SwfStr::from_utf8_str("frame2"),
                data: &code,
            }),
            Tag::SymbolClass(vec![swf::SymbolClassLink {
                id: 0,
                class_name: SwfStr::from_utf8_str("Main"),
            }]),
            Tag::ShowFrame,
        ],
    );
    assert_eq!(signature(&bytes), Some(Compression::Zlib));
    let movie = parse(&bytes).unwrap();
    assert_eq!(movie.header.version, 10);
    assert_eq!(movie.header.compression, Compression::Zlib);
    assert!(movie.header.as3);
    assert_eq!(movie.header.num_frames, 2);
    assert_eq!((movie.header.width, movie.header.height), (550.0, 400.0));
    assert_eq!(movie.header.frame_rate, 24.0);
    assert_eq!(movie.abc.len(), 1);
    let unit = &movie.abc[0];
    assert_eq!(
        (unit.name.as_str(), unit.lazy, unit.sprite, unit.frame),
        ("frame2", true, None, 1)
    );
    assert_eq!(unit.data, code);
    assert_eq!(movie.symbol_classes, vec![(0, "Main".to_string())]);
    assert_eq!(movie.binary.len(), 1);
    assert_eq!(movie.binary[0].embedded_swf(), Some(Compression::None));
    let c = census(&movie);
    assert_eq!((c.abc_units, c.method_bodies, c.abc_code_bytes), (1, 1, 3));
    assert!(c.uses.loader && c.uses.load_bytes && !c.uses.definition_by_name);
    assert_eq!(c.embedded_swfs, 1);
    assert_eq!(c.reach(), Reach::Embedded);
    let inner = parse(&movie.binary[0].data).unwrap();
    assert_eq!(census(&inner).reach(), Reach::Closed);
}

#[test]
fn load_bytes_without_an_embedded_swf_is_generated_code() {
    let code = abc(&["Loader", "loadBytes", "getDefinitionByName"]);
    let bytes = write(
        &header(10, swf::Compression::None, 1),
        &[
            Tag::FileAttributes(FileAttributes::IS_ACTION_SCRIPT_3),
            Tag::DefineBinaryData(swf::DefineBinaryData {
                id: 1,
                data: b"not a movie at all",
            }),
            Tag::DoAbc(&code),
            Tag::ShowFrame,
        ],
    );
    let movie = parse(&bytes).unwrap();
    assert_eq!(movie.binary[0].embedded_swf(), None);
    let c = census(&movie);
    assert!(c.uses.definition_by_name);
    assert_eq!(c.reach(), Reach::Generated);
}

#[test]
fn avm1_blocks_keep_their_owner() {
    let frame = actions(&[Action::Play]);
    let in_sprite = actions(&[Action::Stop]);
    let init = actions(&[Action::NextFrame]);
    let mut loads = push_str("_level1");
    loads.extend(actions(&[Action::Pop]));
    let clip = actions(&[Action::PreviousFrame]);
    let button = actions(&[Action::Stop]);
    let bytes = write(
        &header(6, swf::Compression::Lzma, 2),
        &[
            Tag::DoAction(&frame),
            Tag::DefineSprite(Sprite {
                id: 3,
                num_frames: 2,
                tags: vec![Tag::ShowFrame, Tag::DoAction(&in_sprite), Tag::ShowFrame],
            }),
            Tag::DoInitAction {
                id: 3,
                action_data: &init,
            },
            Tag::DefineButton2(Box::new(swf::Button {
                id: 4,
                is_track_as_menu: false,
                records: vec![],
                actions: vec![ButtonAction {
                    conditions: ButtonActionCondition::OVER_DOWN_TO_OVER_UP,
                    action_data: &button,
                }],
            })),
            Tag::ShowFrame,
            Tag::PlaceObject(Box::new(PlaceObject {
                version: 2,
                action: PlaceObjectAction::Place(3),
                depth: 5,
                matrix: Some(swf::Matrix::IDENTITY),
                color_transform: None,
                ratio: None,
                name: None,
                clip_depth: None,
                class_name: None,
                filters: None,
                background_color: None,
                blend_mode: None,
                clip_actions: Some(ClipActions {
                    all_event_flags: ClipEventFlag::ENTER_FRAME,
                    records: vec![ClipAction {
                        events: ClipEventFlag::ENTER_FRAME,
                        key_code: None,
                        action_data: &clip,
                    }],
                }),
                has_image: false,
                is_bitmap_cached: None,
                is_visible: None,
                amf_data: None,
            })),
            Tag::DoAction(&loads),
            Tag::ShowFrame,
        ],
    );
    assert_eq!(signature(&bytes), Some(Compression::Lzma));
    let movie = parse(&bytes).unwrap();
    assert!(!movie.header.as3);
    let owners: Vec<Owner> = movie.actions.iter().map(|b| b.owner).collect();
    assert_eq!(
        owners,
        vec![
            Owner::Frame {
                sprite: None,
                frame: 0
            },
            Owner::Frame {
                sprite: Some(3),
                frame: 1
            },
            Owner::Init { sprite: 3 },
            Owner::Button {
                button: 4,
                conditions: ButtonActionCondition::OVER_DOWN_TO_OVER_UP.bits()
            },
            Owner::ClipEvent {
                sprite: None,
                frame: 1,
                depth: 5,
                events: ClipEventFlag::ENTER_FRAME.bits()
            },
            Owner::Frame {
                sprite: None,
                frame: 1
            },
        ]
    );
    assert_eq!(movie.actions[0].code, frame);
    let c = census(&movie);
    assert_eq!(c.avm1_blocks, 6);
    assert_eq!(c.avm1_actions, 6 * 2 + 1);
    assert_eq!((c.avm1_unreadable, c.avm1_unknown), (0, 0));
    assert!(c.uses.avm1_load_movie_num);
    assert_eq!(c.reach(), Reach::External);
}

#[test]
fn function_bodies_are_walked() {
    let body = actions(&[Action::Play]);
    let mut outer = Vec::new();
    {
        let mut w = swf::avm1::write::Writer::new(&mut outer);
        w.write_action(&Action::DefineFunction(swf::avm1::types::DefineFunction {
            name: SwfStr::from_utf8_str("f"),
            params: vec![],
            actions: &body,
        }))
        .unwrap();
        w.write_action(&Action::End).unwrap();
    }
    let bytes = write(
        &header(6, swf::Compression::None, 1),
        &[Tag::DoAction(&outer), Tag::ShowFrame],
    );
    let c = census(&parse(&bytes).unwrap());
    assert_eq!(c.avm1_actions, 4);
    assert_eq!(c.reach(), Reach::Closed);
}

#[test]
fn signatures() {
    assert_eq!(signature(b"FWS"), None);
    assert_eq!(
        signature(b"FWS\x0a\x08\x00\x00\x00"),
        Some(Compression::None)
    );
    assert_eq!(signature(b"FWS\x00\x08\x00\x00\x00"), None);
    assert_eq!(signature(b"FWS\x0a\x07\x00\x00\x00"), None);
    assert_eq!(signature(b"GWS\x0a\x08\x00\x00\x00"), None);
    assert!(parse(b"CWS\x0a\x20\x00\x00\x00garbage!").is_err());
}
#[test]
fn timelines_end_like_the_player() {
    let code = actions(&[Action::Play]);
    let mut bytes = write(
        &header(8, swf::Compression::None, 1),
        &[Tag::DoAction(&code), Tag::ShowFrame],
    );
    assert_eq!(&bytes[bytes.len() - 2..], &[0, 0]);
    bytes.truncate(bytes.len() - 2);
    let len = bytes.len() as u32;
    bytes[4..8].copy_from_slice(&len.to_le_bytes());
    let movie = parse(&bytes).unwrap();
    assert_eq!(movie.actions.len(), 1);
    assert!(!movie.truncated && movie.damaged.is_empty());

    bytes.extend_from_slice(&[0x3f, 0x03, 0xff, 0x00, 0x00, 0x00, 1, 2]);
    let len = bytes.len() as u32;
    bytes[4..8].copy_from_slice(&len.to_le_bytes());
    let movie = parse(&bytes).unwrap();
    assert_eq!(movie.actions.len(), 1);
    assert!(movie.truncated);
}

#[test]
fn damaged_tags_are_skipped() {
    let code = actions(&[Action::Stop]);
    let mut body = write(
        &header(8, swf::Compression::None, 1),
        &[Tag::ShowFrame, Tag::DoAction(&code), Tag::ShowFrame],
    );
    let end = body.len() - 2;
    let at = end - 2 - (code.len() + 2) - 2;
    let bad = [(9u16 << 6 | 1).to_le_bytes(), [0x00, 0x00]].concat();
    body.splice(at..at, bad[..3].iter().copied());
    let len = body.len() as u32;
    body[4..8].copy_from_slice(&len.to_le_bytes());
    let movie = parse(&body).unwrap();
    assert_eq!(movie.damaged.len(), 1);
    assert_eq!(movie.damaged[0].0, 9);
    assert_eq!(
        movie.actions[0].owner,
        Owner::Frame {
            sprite: None,
            frame: 1
        }
    );
}
