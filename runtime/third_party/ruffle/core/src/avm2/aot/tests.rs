use super::{Activation, AotMethodSource, AotMethodTable, Error, Method, Value, ops};
use crate::backend::log::LogBackend;
use crate::limits::ExecutionLimit;
use crate::tag_utils::SwfMovieData;
use crate::{PlayerBuilder, PlayerMode};
use std::cell::RefCell;
use std::rc::Rc;
use swf::avm2::read::Reader;
use swf::avm2::types::{AbcFile, Multiname, TraitKind};

/// Built from `Test.as` in this directory.
const TEST_SWF: &[u8] = include_bytes!("test.swf");

#[derive(Clone, Default)]
struct TraceLog(Rc<RefCell<Vec<String>>>);

impl LogBackend for TraceLog {
    fn avm_trace(&self, message: &str) {
        self.0.borrow_mut().push(message.to_string());
    }

    fn avm_warning(&self, _message: &str) {}
}

/// Finds the method index of the instance method `name` of the class `Test`.
fn method_index(abc: &AbcFile, name: &str) -> u32 {
    let string = |index: u32| -> &[u8] { &abc.constant_pool.strings[index as usize - 1] };
    let qname = |index: u32| match &abc.constant_pool.multinames[index as usize - 1] {
        Multiname::QName { name, .. } => string(name.0),
        _ => b"",
    };

    let instance = abc
        .instances
        .iter()
        .find(|instance| qname(instance.name.0) == b"Test")
        .expect("Test class");

    instance
        .traits
        .iter()
        .find_map(|t| match t.kind {
            TraitKind::Method { method, .. } if qname(t.name.0) == name.as_bytes() => {
                Some(method.0)
            }
            _ => None,
        })
        .expect("method")
}

fn native_answer<'gc>(
    activation: &mut Activation<'_, 'gc>,
    method: Method<'gc>,
) -> Result<Value<'gc>, Error<'gc>> {
    let x = activation.local_register(1);
    let result = ops::add(activation, x, 100.into())?;

    ops::return_value(activation, result, method.resolved_return_type())
}

fn native_fails<'gc>(
    activation: &mut Activation<'_, 'gc>,
    _method: Method<'gc>,
) -> Result<Value<'gc>, Error<'gc>> {
    let message = Value::String(crate::string::AvmString::new_utf8(
        activation.gc(),
        "native",
    ));

    Err(Error::from_value(activation, message))
}

struct TestSource;

impl AotMethodSource for TestSource {
    fn methods_for_abc(&self, abc_data: &[u8]) -> Option<Rc<AotMethodTable>> {
        let abc = Reader::new(abc_data).read().expect("valid ABC");

        let mut table = AotMethodTable::new();
        table.insert(method_index(&abc, "answer"), native_answer);
        table.insert(method_index(&abc, "fails"), native_fails);

        Some(Rc::new(table))
    }
}

fn run(source: Option<Rc<dyn AotMethodSource>>) -> Vec<String> {
    let log = TraceLog::default();
    let movie = SwfMovieData::from_data(TEST_SWF, "file:///test.swf".to_string(), None, None)
        .expect("valid SWF");

    let mut builder = PlayerBuilder::new()
        .with_movie(movie)
        .with_log(log.clone())
        .with_player_mode(PlayerMode::Debug);
    if let Some(source) = source {
        builder = builder.with_aot_method_source(source);
    }

    let player = builder.build();
    let mut player = player.lock().unwrap();
    assert!(player.preload(&mut ExecutionLimit::none()));
    player.run_frame();

    log.0.take()
}

#[test]
fn bytecode_runs_without_aot_methods() {
    assert_eq!(
        run(None),
        ["answer: 2", "fails: bytecode", "fails: returned"]
    );
}

#[test]
fn aot_methods_replace_bytecode() {
    assert_eq!(
        run(Some(Rc::new(TestSource))),
        ["answer: 101", "fails: caught native"]
    );
}
