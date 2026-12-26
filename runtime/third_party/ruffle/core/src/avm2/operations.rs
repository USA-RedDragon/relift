//! Implementations of AVM2 operations that take their operands as arguments.
//!
//! The interpreter (`Activation::run_actions`) pops the operands of an op off
//! its stack frame, calls the function here and pushes the result. Keeping the
//! logic in these functions lets other callers, such as ahead-of-time compiled
//! methods, run the exact same behavior without a stack frame.
//!
//! Functions taking a multiname take it as it appears in the constant pool,
//! which may have runtime parts. Its runtime namespace (`ns`) and runtime name
//! (`name`) are passed separately, and must be `Some` exactly when the
//! multiname has that runtime part.
//!
//! Operations that read the scope stack (`find_property`, `new_function`,
//! `new_class`, ...) use the local scope frame of the activation they are
//! given.

use crate::avm2::activation::Activation;
use crate::avm2::class::Class;
use crate::avm2::e4x::{escape_attribute_value, escape_element_value};
use crate::avm2::error::{
    make_error_1016, make_error_1040, make_error_1041, make_error_1065, make_error_1108,
    make_error_1119, make_error_1123, make_error_1127, make_null_or_undefined_error,
};
use crate::avm2::function::FunctionArgs;
use crate::avm2::method::Method;
use crate::avm2::object::{
    ClassObject, FunctionObject, Object, ScriptObject, TObject, XmlListObject,
};
use crate::avm2::value::Value;
use crate::avm2::{Error, Multiname};
use crate::string::AvmString;
use ruffle_macros::istr;

/// Whether `getproperty` and `setproperty` with `multiname` take the fast path
/// (`get_property_fast`, `set_property_fast`) rather than the slow one.
///
/// Only a multiname with a runtime name and no runtime namespace can use
/// the fast path. It usually doesn't activate when the public namespace isn't
/// included in the multiname's namespace set, but it does still activate when
/// the activation is running in interpreter mode.
pub fn uses_fast_path(multiname: &Multiname<'_>, is_interpreter: bool) -> bool {
    multiname.has_lazy_name()
        && !multiname.has_lazy_ns()
        && (multiname.valid_dynamic_name() || is_interpreter)
}

/// Implements `getproperty` with a multiname that has no runtime parts.
pub fn get_property_static<'gc>(
    activation: &mut Activation<'_, 'gc>,
    object: Value<'gc>,
    multiname: &Multiname<'gc>,
) -> Result<Value<'gc>, Error<'gc>> {
    let object = object.null_check(activation, Some(multiname))?;

    object.get_property(multiname, activation)
}

/// Implements `getproperty` with a multiname that has only a runtime name,
/// trying array-like and dictionary lookups by the name's value first.
pub fn get_property_fast<'gc>(
    activation: &mut Activation<'_, 'gc>,
    object: Value<'gc>,
    multiname: &Multiname<'gc>,
    name: Value<'gc>,
) -> Result<Value<'gc>, Error<'gc>> {
    // `MultinameL` is the only form of multiname that allows fast-path
    // or alternate-path lookups based on the local name *value*,
    // rather than it's string representation.

    if let Value::Object(object) = object {
        match name {
            Value::Integer(_) | Value::Number(_) => {
                if let Some(index) = name.try_as_index()
                    && let Some(value) = object.get_index_property(index)
                {
                    return Ok(value);
                }
            }
            Value::Object(name_object) => {
                if let Some(dictionary) = object.as_dictionary_object() {
                    // In JIT mode, indexing into a dictionary with a QName
                    // results in the QName being parsed into a Multiname as
                    // usual, as it would be in `get_property_slow`. For
                    // example, the following code:
                    //
                    // ```
                    // var dict:Dictionary = new Dictionary();
                    // dict[new QName("", "hello")] = "value";
                    // trace(dict["hello"]);
                    // for (var key in dict) {
                    //     trace(getQualifiedClassName(key));
                    // }
                    // ```
                    // traces "value", "String".
                    //
                    // This behavior only appears in JIT mode, not in
                    // interpreter mode. It seems that avmplus intended for
                    // the JIT mode behavior to be the "expected" behavior,
                    // as it asserts in Dictionary code that QNames never
                    // get processed as Dictionary keys. However, this
                    // assert is skipped in non-debug builds of avmplus,
                    // which makes it possible to insert a QName into a
                    // Dictionary in interpreter mode.

                    let disable_fast_path =
                        !activation.is_interpreter() && name_object.as_qname_object().is_some();

                    if !disable_fast_path {
                        return Ok(dictionary.get_property_by_object(name_object));
                    }
                }
            }
            _ => {}
        }
    }

    // If it wasn't actually a fast-path access, fall back to the slow version
    get_property_slow(activation, object, multiname, None, Some(name))
}

/// Implements `getproperty` with a multiname that has runtime parts.
pub fn get_property_slow<'gc>(
    activation: &mut Activation<'_, 'gc>,
    object: Value<'gc>,
    multiname: &Multiname<'gc>,
    ns: Option<Value<'gc>>,
    name: Option<Value<'gc>>,
) -> Result<Value<'gc>, Error<'gc>> {
    let multiname = multiname.fill_with_runtime_parts(activation, ns, name)?;
    let object = object.null_check(activation, Some(&multiname))?;

    object.get_property(&multiname, activation)
}

/// Implements `setproperty` with a multiname that has no runtime parts.
pub fn set_property_static<'gc>(
    activation: &mut Activation<'_, 'gc>,
    object: Value<'gc>,
    multiname: &Multiname<'gc>,
    value: Value<'gc>,
) -> Result<(), Error<'gc>> {
    let object = object.null_check(activation, Some(multiname))?;

    object.set_property(multiname, value, activation)
}

/// Implements `setproperty` with a multiname that has only a runtime name,
/// trying array-like and dictionary stores by the name's value first.
pub fn set_property_fast<'gc>(
    activation: &mut Activation<'_, 'gc>,
    object: Value<'gc>,
    multiname: &Multiname<'gc>,
    name: Value<'gc>,
    value: Value<'gc>,
) -> Result<(), Error<'gc>> {
    // `MultinameL` is the only form of multiname that allows fast-path
    // or alternate-path lookups based on the local name *value*,
    // rather than it's string representation.

    if let Value::Object(object) = object {
        match name {
            Value::Integer(_) | Value::Number(_) => {
                if let Some(index) = name.try_as_index()
                    && let Some(result) = object.set_index_property(activation, index, value)
                {
                    return result;
                }
            }
            Value::Object(name_object) => {
                if let Some(dictionary) = object.as_dictionary_object() {
                    // See comment in `get_property_fast`

                    let disable_fast_path =
                        !activation.is_interpreter() && name_object.as_qname_object().is_some();

                    if !disable_fast_path {
                        dictionary.set_property_by_object(name_object, value, activation.gc());

                        return Ok(());
                    }
                }
            }
            _ => {}
        }
    }

    // If it wasn't actually a fast-path access, fall back to the slow version
    set_property_slow(activation, object, multiname, None, Some(name), value)
}

/// Implements `setproperty` with a multiname that has runtime parts.
pub fn set_property_slow<'gc>(
    activation: &mut Activation<'_, 'gc>,
    object: Value<'gc>,
    multiname: &Multiname<'gc>,
    ns: Option<Value<'gc>>,
    name: Option<Value<'gc>>,
    value: Value<'gc>,
) -> Result<(), Error<'gc>> {
    let multiname = multiname.fill_with_runtime_parts(activation, ns, name)?;
    let object = object.null_check(activation, Some(&multiname))?;

    object.set_property(&multiname, value, activation)
}

/// Implements `initproperty`.
pub fn init_property<'gc>(
    activation: &mut Activation<'_, 'gc>,
    object: Value<'gc>,
    multiname: &Multiname<'gc>,
    ns: Option<Value<'gc>>,
    name: Option<Value<'gc>>,
    value: Value<'gc>,
) -> Result<(), Error<'gc>> {
    let multiname = multiname.fill_with_runtime_parts(activation, ns, name)?;
    let object = object.null_check(activation, Some(&multiname))?;

    object.init_property(&multiname, value, activation)
}

/// Implements `deleteproperty`, returning whether the property was deleted.
pub fn delete_property<'gc>(
    activation: &mut Activation<'_, 'gc>,
    object: Value<'gc>,
    multiname: &Multiname<'gc>,
    ns: Option<Value<'gc>>,
    name: Option<Value<'gc>>,
) -> Result<bool, Error<'gc>> {
    // default path for static names
    if !multiname.has_lazy_component() {
        let object = object.null_check(activation, Some(multiname))?;

        return object.delete_property(activation, multiname);
    }

    if let Some(name_value) = name.filter(|_| multiname.has_lazy_name()) {
        // side path for dictionary/arrays (TODO)
        if !multiname.has_lazy_ns() {
            // `MultinameL` is the only form of multiname that allows fast-path
            // or alternate-path lookups based on the local name *value*,
            // rather than it's string representation.

            if let Some(name_object) = name_value.as_object()
                && let Some(dictionary) = object.as_object().and_then(|o| o.as_dictionary_object())
            {
                dictionary.delete_property_by_object(name_object, activation.gc());

                return Ok(true);
            }
        }

        // main path for dynamic names
        if name_value
            .as_object()
            .and_then(|o| o.as_xml_list_object())
            .is_some()
        {
            // ECMA-357 11.3.1 The delete Operator
            // If the type of the operand is XMLList, then a TypeError exception is thrown.
            return Err(make_error_1119(activation));
        }
    }

    let multiname = multiname.fill_with_runtime_parts(activation, ns, name)?;
    let object = object.null_check(activation, Some(&multiname))?;

    object.delete_property(activation, &multiname)
}

/// Coerce the receiver of a super op to the activation's bound superclass.
fn super_receiver<'gc>(
    activation: &mut Activation<'_, 'gc>,
    receiver: Value<'gc>,
    multiname: &Multiname<'gc>,
) -> Result<(ClassObject<'gc>, Object<'gc>), Error<'gc>> {
    let bound_superclass_object = activation
        .bound_superclass_object()
        .expect("Expected a superclass when running callsuper");

    // Ensure the receiver is of the correct type
    let receiver =
        receiver.coerce_to_type(activation, bound_superclass_object.inner_class_definition())?;

    let receiver = receiver
        .null_check(activation, Some(multiname))?
        .as_object()
        .expect("Super ops should not appear in primitive functions");

    Ok((bound_superclass_object, receiver))
}

/// Implements `getsuper`, using the activation's bound superclass.
pub fn get_super<'gc>(
    activation: &mut Activation<'_, 'gc>,
    receiver: Value<'gc>,
    multiname: &Multiname<'gc>,
    ns: Option<Value<'gc>>,
    name: Option<Value<'gc>>,
) -> Result<Value<'gc>, Error<'gc>> {
    let multiname = multiname.fill_with_runtime_parts(activation, ns, name)?;
    let (bound_superclass_object, receiver) = super_receiver(activation, receiver, &multiname)?;

    bound_superclass_object.get_super(&multiname, receiver, activation)
}

/// Implements `setsuper`, using the activation's bound superclass.
pub fn set_super<'gc>(
    activation: &mut Activation<'_, 'gc>,
    receiver: Value<'gc>,
    multiname: &Multiname<'gc>,
    ns: Option<Value<'gc>>,
    name: Option<Value<'gc>>,
    value: Value<'gc>,
) -> Result<(), Error<'gc>> {
    let multiname = multiname.fill_with_runtime_parts(activation, ns, name)?;
    let (bound_superclass_object, receiver) = super_receiver(activation, receiver, &multiname)?;

    bound_superclass_object.set_super(&multiname, value, receiver, activation)
}

/// Implements `callsuper`, using the activation's bound superclass.
pub fn call_super<'gc>(
    activation: &mut Activation<'_, 'gc>,
    receiver: Value<'gc>,
    multiname: &Multiname<'gc>,
    ns: Option<Value<'gc>>,
    name: Option<Value<'gc>>,
    args: FunctionArgs<'_, 'gc>,
) -> Result<Value<'gc>, Error<'gc>> {
    let multiname = multiname.fill_with_runtime_parts(activation, ns, name)?;
    let (bound_superclass_object, receiver) = super_receiver(activation, receiver, &multiname)?;

    bound_superclass_object.call_super(&multiname, receiver, args, activation)
}

/// Implements `callproperty` and `callpropvoid`.
pub fn call_property<'gc>(
    activation: &mut Activation<'_, 'gc>,
    receiver: Value<'gc>,
    multiname: &Multiname<'gc>,
    ns: Option<Value<'gc>>,
    name: Option<Value<'gc>>,
    args: FunctionArgs<'_, 'gc>,
) -> Result<Value<'gc>, Error<'gc>> {
    let multiname = multiname.fill_with_runtime_parts(activation, ns, name)?;
    let receiver = receiver.null_check(activation, Some(&multiname))?;

    receiver.call_property(&multiname, args, activation)
}

/// Implements `callproplex`: the property is called with a null receiver.
pub fn call_prop_lex<'gc>(
    activation: &mut Activation<'_, 'gc>,
    receiver: Value<'gc>,
    multiname: &Multiname<'gc>,
    ns: Option<Value<'gc>>,
    name: Option<Value<'gc>>,
    args: FunctionArgs<'_, 'gc>,
) -> Result<Value<'gc>, Error<'gc>> {
    let multiname = multiname.fill_with_runtime_parts(activation, ns, name)?;
    let receiver = receiver.null_check(activation, Some(&multiname))?;
    let function = receiver.get_property(&multiname, activation)?;

    function.call(activation, Value::Null, args)
}

/// Implements `callstatic`: calls `method` (which must be class-bound) on
/// `receiver`.
pub fn call_static<'gc>(
    activation: &mut Activation<'_, 'gc>,
    method: Method<'gc>,
    receiver: Value<'gc>,
    args: FunctionArgs<'_, 'gc>,
) -> Result<Value<'gc>, Error<'gc>> {
    // Ensure receiver is of the correct type
    let bound_class = method
        .bound_class()
        .expect("Verifier ensures callstatic methods are classbound");

    let receiver = receiver.coerce_to_type(activation, bound_class)?;

    let superclass_object = method.default_superclass_object();

    // TODO: Use the correct scope
    let scope = activation.create_scopechain();

    let function =
        FunctionObject::from_method(activation.context, method, scope, None, superclass_object);

    function.call(activation, receiver, args)
}

/// Implements `constructprop`.
pub fn construct_prop<'gc>(
    activation: &mut Activation<'_, 'gc>,
    source: Value<'gc>,
    multiname: &Multiname<'gc>,
    ns: Option<Value<'gc>>,
    name: Option<Value<'gc>>,
    args: FunctionArgs<'_, 'gc>,
) -> Result<Value<'gc>, Error<'gc>> {
    let multiname = multiname.fill_with_runtime_parts(activation, ns, name)?;
    let source = source.null_check(activation, Some(&multiname))?;

    source.construct_prop(activation, &multiname, args)
}

/// Implements `constructsuper`, using the activation's bound superclass.
pub fn construct_super<'gc>(
    activation: &mut Activation<'_, 'gc>,
    receiver: Value<'gc>,
    args: FunctionArgs<'_, 'gc>,
) -> Result<(), Error<'gc>> {
    let receiver = receiver.null_check(activation, None)?;

    let bound_superclass_object = activation
        .bound_superclass_object()
        .expect("Superclass object is required to run super_init");

    bound_superclass_object.call_init(receiver, args, activation)?;

    Ok(())
}

/// Implements `getdescendants`.
pub fn get_descendants<'gc>(
    activation: &mut Activation<'_, 'gc>,
    object: Value<'gc>,
    multiname: &Multiname<'gc>,
    ns: Option<Value<'gc>>,
    name: Option<Value<'gc>>,
) -> Result<Value<'gc>, Error<'gc>> {
    let multiname = multiname.fill_with_runtime_parts(activation, ns, name)?;
    let object = object.null_check(activation, None)?;

    if let Some(descendants) = object
        .as_object()
        .and_then(|o| o.xml_descendants(activation, &multiname))
    {
        Ok(descendants.into())
    } else {
        // Even if it's an object with the "descendants" property, we won't support it.
        let class = object.instance_class(activation);

        Err(make_error_1016(activation, class))
    }
}

/// Implements `findproperty`: searches the scope stack, then the outer scope
/// chain, falling back to the global scope.
pub fn find_property<'gc>(
    activation: &mut Activation<'_, 'gc>,
    multiname: &Multiname<'gc>,
    ns: Option<Value<'gc>>,
    name: Option<Value<'gc>>,
) -> Result<Value<'gc>, Error<'gc>> {
    let multiname = multiname.fill_with_runtime_parts(activation, ns, name)?;

    Ok(activation
        .find_definition(&multiname)?
        .unwrap_or_else(|| activation.global_scope()))
}

/// Implements `findpropstrict`: like `find_property`, but throws a
/// `ReferenceError` when nothing defines the name.
pub fn find_prop_strict<'gc>(
    activation: &mut Activation<'_, 'gc>,
    multiname: &Multiname<'gc>,
    ns: Option<Value<'gc>>,
    name: Option<Value<'gc>>,
) -> Result<Value<'gc>, Error<'gc>> {
    let multiname = multiname.fill_with_runtime_parts(activation, ns, name)?;

    activation
        .find_definition(&multiname)?
        .ok_or_else(|| make_error_1065(activation, &multiname))
}

/// Implements `finddef`: the global object of the script defining
/// `multiname`, which must not have runtime parts.
pub fn find_def<'gc>(
    activation: &mut Activation<'_, 'gc>,
    multiname: &Multiname<'gc>,
) -> Result<Object<'gc>, Error<'gc>> {
    let (_, script) = activation
        .domain()
        .find_defining_script(activation, multiname)?;

    script.globals(activation.context)
}

/// Implements `newactivation` for a method whose activation class is
/// `activation_class`.
pub fn new_activation<'gc>(
    activation: &mut Activation<'_, 'gc>,
    activation_class: Class<'gc>,
) -> Object<'gc> {
    // Create the activation object. Activation objects don't have prototypes,
    // and we can give it the Class's vtable because `Class::for_activation`
    // ensures there are only slots on the vtable.
    ScriptObject::custom_object(
        activation.gc(),
        activation_class,
        None,
        activation_class.vtable(),
    )
}

/// Implements `newcatch` for the exception handler `index` of `method`, which
/// must have been verified.
pub fn new_catch<'gc>(
    activation: &mut Activation<'_, 'gc>,
    method: Method<'gc>,
    index: usize,
) -> Object<'gc> {
    // TODO can we store the catch class in the op?
    let verified_info = method.get_verified_info();
    let exception_list = &verified_info.exceptions;

    let catch_class = &exception_list[index].catch_class;

    if let Some(catch_class) = catch_class {
        // Catch objects don't have prototypes, and we can give it the
        // Class's vtable because the only trait on the vtable is a single
        // const-slot.
        ScriptObject::custom_object(activation.gc(), *catch_class, None, catch_class.vtable())
    } else {
        // for `finally` scopes, FP just creates a normal object.
        ScriptObject::new_object(activation.context)
    }
}

/// Implements `newobject`. `entries` holds the name and value of each
/// property in the order they were pushed: name, value, name, value, ...
pub fn new_object<'gc>(
    activation: &mut Activation<'_, 'gc>,
    entries: FunctionArgs<'_, 'gc>,
) -> Result<Object<'gc>, Error<'gc>> {
    let object = ScriptObject::new_object(activation.context);

    for i in (0..entries.len() / 2).rev() {
        let value = entries.get_at(2 * i + 1);
        let name = entries.get_at(2 * i);

        object.set_dynamic_property(name.coerce_to_string(activation)?, value, activation.gc());
    }

    Ok(object)
}

/// Implements `newfunction`: a closure of `method` over the activation's
/// current scope chain.
pub fn new_function<'gc>(
    activation: &mut Activation<'_, 'gc>,
    method: Method<'gc>,
) -> FunctionObject<'gc> {
    let scope = activation.create_scopechain();

    FunctionObject::from_method(activation.context, method, scope, None, None)
}

/// Implements `newclass`: constructs the class object of `class` with the base
/// class `base_value`, capturing the activation's current scope chain.
pub fn new_class<'gc>(
    activation: &mut Activation<'_, 'gc>,
    base_value: Value<'gc>,
    class: Class<'gc>,
) -> Result<ClassObject<'gc>, Error<'gc>> {
    // When constructing the early classes `Object` and `Class` during globals
    // initialization, we reuse the ClassObject already constructed in
    // `globals::init_early_classes` so that we don't create duplicate
    // ClassObjects for them. We do still run their class initializers now.
    if class == activation.avm2().class_defs().object {
        let object_class = activation.avm2().classes().object;
        object_class.run_class_initializer(activation)?;

        return Ok(object_class);
    } else if class == activation.avm2().class_defs().class {
        let class_class = activation.avm2().classes().class;
        class_class.run_class_initializer(activation)?;

        return Ok(class_class);
    }

    // Otherwise, go through the regular ClassObject construction logic

    let class_class = activation.avm2().class_defs().class;
    let base_class = base_value.coerce_to_type(activation, class_class)?;

    let base_class = match base_class {
        Value::Object(o) if let Some(class_obj) = o.as_class_object() => Some(class_obj),
        Value::Null => None,
        _ => unreachable!("Coercion to Class must return Class or null"),
    };

    // Ensure the provided superclass matches the declared superclass
    if base_class.is_none() && class.super_class().is_some() {
        return Err(make_null_or_undefined_error(activation, Value::Null, None));
    } else if base_class.map(|c| c.inner_class_definition()) != class.super_class() {
        return Err(make_error_1108(activation));
    }

    // Finally, actually construct the ClassObject
    ClassObject::from_class(activation, class, base_class)
}

/// Implements `applytype`.
pub fn apply_type<'gc>(
    activation: &mut Activation<'_, 'gc>,
    base: Value<'gc>,
    args: &[Value<'gc>],
) -> Result<ClassObject<'gc>, Error<'gc>> {
    let base = base
        .as_object()
        .ok_or_else(|| make_error_1127(activation))?;

    base.apply(activation, args)
}

/// Implements `in`.
pub fn has_property_in<'gc>(
    activation: &mut Activation<'_, 'gc>,
    name_value: Value<'gc>,
    value: Value<'gc>,
) -> Result<bool, Error<'gc>> {
    let value = value.null_check(activation, None)?;

    match value {
        Value::Object(obj) => {
            if let Some(dictionary) = obj.as_dictionary_object()
                && let Some(name_object) = name_value.as_object()
            {
                return Ok(dictionary.has_property_by_object(name_object));
            }

            let name = name_value.coerce_to_string(activation)?;
            let multiname = Multiname::new(activation.avm2().find_public_namespace(), name);

            obj.has_property_via_in(activation, &multiname)
        }
        _ => {
            let name = name_value.coerce_to_string(activation)?;
            let multiname = Multiname::new(activation.avm2().find_public_namespace(), name);

            if value.has_trait(activation, &multiname) {
                Ok(true)
            } else if let Some(proto) = value.proto(activation) {
                Ok(proto.has_property(&multiname))
            } else {
                // This condition can't be met, since `Value::proto` always
                // returns `Some` for primitives)
                unreachable!()
            }
        }
    }
}

/// Implements `hasnext`, returning the next enumerant index.
pub fn has_next<'gc>(
    activation: &mut Activation<'_, 'gc>,
    value: Value<'gc>,
    cur_index: Value<'gc>,
) -> Result<Value<'gc>, Error<'gc>> {
    let cur_index = cur_index.coerce_to_i32(activation)?;

    if cur_index < 0 {
        return Ok(0.into());
    }

    let object = match value {
        Value::Undefined | Value::Null => None,
        Value::Object(obj) => Some(obj),
        _ => value.proto(activation),
    };

    if let Some(object) = object {
        Ok(object
            .get_next_enumerant(cur_index as u32, activation)?
            .into())
    } else {
        Ok(0.into())
    }
}

/// Implements `hasnext2` on the values of its object and index registers.
///
/// Returns `None` when the registers are left unchanged and the result is
/// `false`; otherwise the new object and index register values, the result
/// being whether the index is nonzero.
pub fn has_next_2<'gc>(
    activation: &mut Activation<'_, 'gc>,
    object_reg: Value<'gc>,
    index_reg: Value<'gc>,
) -> Result<Option<(Value<'gc>, u32)>, Error<'gc>> {
    let cur_index = index_reg.coerce_to_i32(activation)?;

    if cur_index < 0 {
        return Ok(None);
    }

    let mut cur_index = cur_index as u32;

    let mut result_value = object_reg;
    let mut object = None;

    match object_reg {
        Value::Undefined | Value::Null => {
            cur_index = 0;
        }
        Value::Object(obj) => {
            object = obj.proto();
            cur_index = obj.get_next_enumerant(cur_index, activation)?;
        }
        value => {
            let proto = value.proto(activation);
            if let Some(proto) = proto {
                object = proto.proto();
                cur_index = proto.get_next_enumerant(cur_index, activation)?;
            }
        }
    };

    while let (Some(cur_object), 0) = (object, cur_index) {
        cur_index = cur_object.get_next_enumerant(cur_index, activation)?;
        result_value = cur_object.into();

        object = cur_object.proto();
    }

    if cur_index == 0 {
        result_value = Value::Null;
    }

    Ok(Some((result_value, cur_index)))
}

/// Implements `nextname`.
pub fn next_name<'gc>(
    activation: &mut Activation<'_, 'gc>,
    value: Value<'gc>,
    cur_index: Value<'gc>,
) -> Result<Value<'gc>, Error<'gc>> {
    let cur_index = cur_index.coerce_to_i32(activation)?;

    if cur_index <= 0 {
        return Ok(Value::Null);
    }

    let object = match value.null_check(activation, None)? {
        Value::Object(obj) => obj,
        value => value
            .proto(activation)
            .expect("Primitives always have a prototype"),
    };

    object.get_enumerant_name(cur_index as u32, activation)
}

/// Implements `nextvalue`.
pub fn next_value<'gc>(
    activation: &mut Activation<'_, 'gc>,
    value: Value<'gc>,
    cur_index: Value<'gc>,
) -> Result<Value<'gc>, Error<'gc>> {
    let cur_index = cur_index.coerce_to_i32(activation)?;

    if cur_index <= 0 {
        return Ok(Value::Undefined);
    }

    let object = match value.null_check(activation, None)? {
        Value::Object(obj) => obj,
        value => value
            .proto(activation)
            .expect("Primitives always have a prototype"),
    };

    object.get_enumerant_value(cur_index as u32, activation)
}

/// Implements `istypelate`.
pub fn is_type_late<'gc>(
    activation: &mut Activation<'_, 'gc>,
    value: Value<'gc>,
    type_value: Value<'gc>,
) -> Result<bool, Error<'gc>> {
    let Some(type_object) = type_value.as_object().and_then(|o| o.as_class_object()) else {
        return Err(make_error_1041(activation));
    };

    Ok(value.is_of_type(type_object.inner_class_definition()))
}

/// Implements `astypelate`.
pub fn as_type_late<'gc>(
    activation: &mut Activation<'_, 'gc>,
    value: Value<'gc>,
    class: Value<'gc>,
) -> Result<Value<'gc>, Error<'gc>> {
    if matches!(class, Value::Undefined) {
        return Err(make_null_or_undefined_error(activation, class, None));
    }

    if let Some(class) = class.as_object() {
        let Some(class) = class.as_class_object() else {
            return Err(make_error_1041(activation));
        };

        if value.is_of_type(class.inner_class_definition()) {
            Ok(value)
        } else {
            Ok(Value::Null)
        }
    } else {
        // Primitive values and null both throw this error
        Err(make_null_or_undefined_error(activation, Value::Null, None))
    }
}

/// Implements `instanceof`.
pub fn instance_of<'gc>(
    activation: &mut Activation<'_, 'gc>,
    value: Value<'gc>,
    type_value: Value<'gc>,
) -> Result<bool, Error<'gc>> {
    let Some(type_object) = type_value.as_object() else {
        return Err(make_error_1040(activation));
    };

    if type_object.as_class_object().is_none() && type_object.as_function_object().is_none() {
        return Err(make_error_1040(activation));
    };

    match value {
        Value::Undefined => Err(make_null_or_undefined_error(activation, value, None)),
        Value::Null => Ok(false),
        value => Ok(value.is_instance_of(activation, type_object)),
    }
}

/// Implements `typeof`.
pub fn type_of<'gc>(activation: &mut Activation<'_, 'gc>, value: Value<'gc>) -> AvmString<'gc> {
    match value {
        Value::Undefined => istr!(activation, "undefined"),
        Value::Null => istr!(activation, "object"),
        Value::Bool(_) => istr!(activation, "boolean"),
        Value::Number(_) | Value::Integer(_) => istr!(activation, "number"),
        Value::Object(o) => {
            let classes = activation.avm2().class_defs();

            if o.as_function_object().is_some() {
                if o.instance_class() == classes.function {
                    istr!(activation, "function")
                } else {
                    // Subclasses always have a typeof = "object"
                    istr!(activation, "object")
                }
            } else if o.as_xml_object().is_some() || o.as_xml_list_object().is_some() {
                if o.instance_class() == classes.xml_list || o.instance_class() == classes.xml {
                    istr!(activation, "xml")
                } else {
                    // Subclasses always have a typeof = "object"
                    istr!(activation, "object")
                }
            } else {
                istr!(activation, "object")
            }
        }
        Value::String(_) => istr!(activation, "string"),
    }
}

/// Implements `checkfilter`: throws unless `value` is XML or an XMLList.
pub fn check_filter<'gc>(
    activation: &mut Activation<'_, 'gc>,
    value: Value<'gc>,
) -> Result<Value<'gc>, Error<'gc>> {
    let xml = activation.avm2().class_defs().xml;
    let xml_list = activation.avm2().class_defs().xml_list;
    let value = value.null_check(activation, None)?;

    if value.is_of_type(xml) || value.is_of_type(xml_list) {
        Ok(value)
    } else {
        let class = value.instance_class(activation);

        Err(make_error_1123(activation, class))
    }
}

/// Implements `esc_xattr`.
pub fn esc_xattr<'gc>(
    activation: &mut Activation<'_, 'gc>,
    value: Value<'gc>,
) -> Result<AvmString<'gc>, Error<'gc>> {
    let s = value.coerce_to_string(activation)?;

    // Implementation of `EscapeAttributeValue` from ECMA-357(10.2.1.2)
    let r = escape_attribute_value(s);
    Ok(AvmString::new(activation.gc(), r))
}

/// Implements `esc_xelem`.
pub fn esc_elem<'gc>(
    activation: &mut Activation<'_, 'gc>,
    value: Value<'gc>,
) -> Result<AvmString<'gc>, Error<'gc>> {
    // We explicitly call toXMLString on Xml/XmlListObject since the toString of these objects have special handling for simple content, which is not used here.
    Ok(match value {
        Value::Object(o) if let Some(x) = o.as_xml_object() => x.as_xml_string(activation),
        Value::Object(o) if let Some(x) = o.as_xml_list_object() => x.as_xml_string(activation),
        // contrary to the avmplus documentation, this escapes the value on the top of the stack using EscapeElementValue from ECMA-357 *NOT* EscapeAttributeValue.
        x => AvmString::new(
            activation.gc(),
            escape_element_value(x.coerce_to_string(activation)?),
        ),
    })
}

/// Implements `add`.
pub fn add<'gc>(
    activation: &mut Activation<'_, 'gc>,
    value1: Value<'gc>,
    value2: Value<'gc>,
) -> Result<Value<'gc>, Error<'gc>> {
    Ok(match (value1, value2) {
        (Value::Integer(n1), Value::Integer(n2)) => {
            if let Some(res) = n1.checked_add(n2) {
                res.into()
            } else {
                ((n1 as i64 + n2 as i64) as f64).into()
            }
        }
        (Value::Integer(n1), Value::Number(n2)) => (n1 as f64 + n2).into(),
        (Value::Number(n1), Value::Integer(n2)) => (n1 + n2 as f64).into(),
        (Value::Number(n1), Value::Number(n2)) => (n1 + n2).into(),
        (Value::String(s), value2) => Value::String(AvmString::concat(
            activation.gc(),
            s,
            value2.coerce_to_string(activation)?,
        )),
        (value1, Value::String(s)) => Value::String(AvmString::concat(
            activation.gc(),
            value1.coerce_to_string(activation)?,
            s,
        )),
        (Value::Object(value1), Value::Object(value2))
            if (value1.as_xml_list_object().is_some() || value1.as_xml_object().is_some())
                && (value2.as_xml_list_object().is_some() || value2.as_xml_object().is_some()) =>
        {
            let list = XmlListObject::new(activation, None, None);
            // NOTE: Use append here since that correctly sets target property/object.
            list.append(value1.into(), activation.gc());
            list.append(value2.into(), activation.gc());
            list.into()
        }
        (value1, value2) => {
            let prim_value1 = value1.coerce_to_primitive(None, activation)?;
            let prim_value2 = value2.coerce_to_primitive(None, activation)?;

            match (prim_value1, prim_value2) {
                (Value::String(s), value2) => Value::String(AvmString::concat(
                    activation.gc(),
                    s,
                    value2.coerce_to_string(activation)?,
                )),
                (value1, Value::String(s)) => Value::String(AvmString::concat(
                    activation.gc(),
                    value1.coerce_to_string(activation)?,
                    s,
                )),
                (value1, value2) => Value::Number(
                    value1.coerce_to_number(activation)? + value2.coerce_to_number(activation)?,
                ),
            }
        }
    })
}

/// Implements `returnvalue`: coerces `value` to the method's resolved return
/// type, if any.
pub fn return_value<'gc>(
    activation: &mut Activation<'_, 'gc>,
    value: Value<'gc>,
    return_type: Option<Class<'gc>>,
) -> Result<Value<'gc>, Error<'gc>> {
    if let Some(return_type) = return_type {
        value.coerce_to_type(activation, return_type)
    } else {
        Ok(value)
    }
}

/// Implements `returnvoid`: the default value of the method's resolved return
/// type, if any.
pub fn return_void(return_type: Option<Class<'_>>) -> Value<'_> {
    // Manual coerce_to_type

    if let Some(return_type) = return_type {
        if return_type.is_builtin_void() {
            Value::Undefined
        } else if return_type.is_builtin_numeric() {
            0.into()
        } else if return_type.is_builtin_boolean() {
            false.into()
        } else {
            Value::Null
        }
    } else {
        Value::Undefined
    }
}

/// Whether an exception handler whose type is `target_class` (`None` for a
/// typeless `catch(e:*)`) catches the thrown value `error`.
pub fn exception_matches<'gc>(error: Value<'gc>, target_class: Option<Class<'gc>>) -> bool {
    if let Some(target_class) = target_class {
        // This ensures null and undefined don't match
        error.is_of_type(target_class)
    } else {
        // A typeless catch block (i.e. `catch(err:*) { ... }`) will
        // always match.
        true
    }
}
