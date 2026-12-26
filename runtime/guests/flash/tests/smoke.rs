use std::rc::Rc;

use relift_flash_runtime::aot::{
    Activation, AotMethodSource, AotMethodTable, Error, Method, Value, ops,
};
use relift_flash_runtime::ruffle_core::swf::avm2::read::Reader;
use relift_flash_runtime::ruffle_core::swf::avm2::types::{AbcFile, Multiname, TraitKind};
use relift_flash_runtime::run_swf;

const TEST_SWF: &[u8] = include_bytes!("../../../third_party/ruffle/core/src/avm2/aot/test.swf");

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
        .expect("the movie has a Test class");
    instance
        .traits
        .iter()
        .find_map(|t| match t.kind {
            TraitKind::Method { method, .. } if qname(t.name.0) == name.as_bytes() => {
                Some(method.0)
            }
            _ => None,
        })
        .expect("Test has the method")
}

fn native_answer<'gc>(
    activation: &mut Activation<'_, 'gc>,
    method: Method<'gc>,
) -> Result<Value<'gc>, Error<'gc>> {
    let x = activation.local_register(1);
    let result = ops::add(activation, x, 1000.into())?;
    ops::return_value(activation, result, method.resolved_return_type())
}

struct Source;

impl AotMethodSource for Source {
    fn methods_for_abc(&self, abc_data: &[u8]) -> Option<Rc<AotMethodTable>> {
        let abc = Reader::new(abc_data).read().expect("the ABC file reads");
        let mut table = AotMethodTable::new();
        table.insert(method_index(&abc, "answer"), native_answer);
        Some(Rc::new(table))
    }
}

#[test]
fn the_movie_traces_from_bytecode() {
    let traces = run_swf(TEST_SWF, 3, None).expect("the movie runs");
    assert_eq!(traces, ["answer: 2", "fails: bytecode", "fails: returned"]);
}

#[test]
fn an_aot_method_source_replaces_a_method() {
    let traces = run_swf(TEST_SWF, 3, Some(Rc::new(Source))).expect("the movie runs");
    assert_eq!(
        traces,
        ["answer: 1001", "fails: bytecode", "fails: returned"]
    );
}

#[test]
fn a_non_swf_is_rejected() {
    assert!(run_swf(b"not a movie", 1, None).is_err());
}
