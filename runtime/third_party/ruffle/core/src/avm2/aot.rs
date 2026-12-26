//! Support for running AVM2 methods as ahead-of-time compiled native code.
//!
//! This module is only available with the `aot` feature. It is meant for
//! embedders that compile the ABC bytecode of a SWF ahead of time into native
//! code, and want Ruffle to run that code instead of interpreting the
//! bytecode, while still using Ruffle's object model and player globals.
//!
//! # Installing native methods
//!
//! An embedder implements [`AotMethodSource`] and passes it to
//! [`PlayerBuilder::with_aot_method_source`](crate::PlayerBuilder::with_aot_method_source).
//! Whenever Ruffle loads an ABC file from a `DoAbc` or `DoAbc2` tag, it calls
//! [`AotMethodSource::methods_for_abc`] with the exact bytes of that ABC
//! file (the tag's data, after its flags and name). An ahead-of-time compiler
//! can identify an ABC file offline by those same bytes, for example by
//! their SHA-256 hash. The returned [`AotMethodTable`] maps indices in the
//! ABC file's method list to native functions.
//!
//! When a `Method` with a body is created for a method index found in the
//! table, calling that method runs the native function instead of the
//! interpreter. Everything else about the call stays the same: the
//! method is verified on its first call (so a `VerifyError` is thrown just
//! as for interpreted code), the receiver and the arguments are coerced to
//! the method's signature and stored in the local registers of a fresh
//! stack frame (local 0 is `this`, then the parameters, then the `rest` or
//! `arguments` array, as the `NEED_REST` and `NEED_ARGUMENTS` flags ask), and
//! the call is recorded on the call stack.
//!
//! # Writing native methods
//!
//! An [`AotMethodImpl`] gets the [`Activation`] of the call and the
//! [`Method`] being run. The activation's stack frame holds the method's
//! `num_locals` local registers ([`Activation::local_register`],
//! [`Activation::set_local_register`]) followed by room for `max_stack`
//! operands ([`Activation::push_stack`], [`Activation::pop_stack`]). Local
//! scopes are pushed with [`Activation::push_scope`] and are popped
//! automatically when the method returns.
//!
//! The functions in [`ops`] implement the bytecode operations that touch the
//! object model, taking their operands as arguments; the interpreter itself
//! calls them, so native code behaves exactly like interpreted code. The
//! remaining operations are methods of [`Value`] and [`Object`] (for example
//! [`Value::coerce_to_i32`] or [`Value::abstract_lt`]).
//!
//! Operands that bytecode gives as constant pool indices are resolved with
//! the method's [`TranslationUnit`] (`Method::translation_unit`): for example
//! `TranslationUnit::pool_maybe_uninitialized_multiname`,
//! `TranslationUnit::load_method` and `TranslationUnit::load_class`. Types
//! named by `coerce`, `astype` and `istype` are resolved with [`lookup_class`].
//!
//! The verified method (`Method::get_verified_info`) also holds the class
//! that [`ops::new_activation`] needs (`VerifiedMethodInfo::activation_class`)
//! and the exception list that [`ops::new_catch`] indexes.
//!
//! Exception handlers use the verified method's exception list: a thrown
//! [`Error`] whose [`Error::as_avm_error`] value satisfies
//! [`ops::exception_matches`] for the handler's `target_class` is caught; any
//! other error propagates by returning it.
//!
//! A native method returns its result coerced with [`ops::return_value`] or
//! [`ops::return_void`], using `Method::resolved_return_type`. Long-running
//! loops should call [`Activation::timeout_check`] on backward branches, as
//! the interpreter does.

use std::collections::HashMap;
use std::rc::Rc;

pub use crate::avm2::Avm2;
pub use crate::avm2::activation::Activation;
pub use crate::avm2::class::Class;
pub use crate::avm2::domain::Domain;
pub use crate::avm2::error::Error;
pub use crate::avm2::function::FunctionArgs;
pub use crate::avm2::method::{Method, NativeMethodImpl};
pub use crate::avm2::multiname::Multiname;
pub use crate::avm2::namespace::Namespace;
pub use crate::avm2::object::{
    ArrayObject, ClassObject, FunctionObject, NamespaceObject, Object, ScriptObject, TObject,
};
pub use crate::avm2::qname::QName;
pub use crate::avm2::scope::{Scope, ScopeChain};
pub use crate::avm2::script::{Script, TranslationUnit};
pub use crate::avm2::value::Value;
pub use crate::avm2::verify::{Exception, VerifiedMethodInfo, lookup_class};
pub use gc_arena;

/// Bytecode operations that take their operands as arguments.
pub mod ops {
    pub use crate::avm2::operations::*;

    use super::{Activation, Error, Multiname, Value};

    /// Implements `getproperty`, choosing the static, fast or slow path as
    /// the verifier does.
    pub fn get_property<'gc>(
        activation: &mut Activation<'_, 'gc>,
        object: Value<'gc>,
        multiname: &Multiname<'gc>,
        ns: Option<Value<'gc>>,
        name: Option<Value<'gc>>,
    ) -> Result<Value<'gc>, Error<'gc>> {
        if !multiname.has_lazy_component() {
            get_property_static(activation, object, multiname)
        } else if let Some(name) = name
            && uses_fast_path(multiname, activation.is_interpreter())
        {
            get_property_fast(activation, object, multiname, name)
        } else {
            get_property_slow(activation, object, multiname, ns, name)
        }
    }

    /// Implements `setproperty`, choosing the static, fast or slow path as
    /// the verifier does.
    pub fn set_property<'gc>(
        activation: &mut Activation<'_, 'gc>,
        object: Value<'gc>,
        multiname: &Multiname<'gc>,
        ns: Option<Value<'gc>>,
        name: Option<Value<'gc>>,
        value: Value<'gc>,
    ) -> Result<(), Error<'gc>> {
        if !multiname.has_lazy_component() {
            set_property_static(activation, object, multiname, value)
        } else if let Some(name) = name
            && uses_fast_path(multiname, activation.is_interpreter())
        {
            set_property_fast(activation, object, multiname, name, value)
        } else {
            set_property_slow(activation, object, multiname, ns, name, value)
        }
    }
}

/// A native function that runs in place of an ABC method's bytecode.
///
/// See the [module documentation](self) for what the activation holds when
/// it is called.
pub type AotMethodImpl =
    for<'gc> fn(&mut Activation<'_, 'gc>, Method<'gc>) -> Result<Value<'gc>, Error<'gc>>;

/// Native functions for the methods of one ABC file, by method index.
pub type AotMethodTable = HashMap<u32, AotMethodImpl>;

/// Supplies native functions for the ABC files a movie loads.
pub trait AotMethodSource {
    /// Returns the native functions for the ABC file whose bytes are
    /// `abc_data`, or `None` to interpret all of its methods.
    ///
    /// This is called once for every `DoAbc` and `DoAbc2` tag that is
    /// loaded. Player globals are never passed here.
    fn methods_for_abc(&self, abc_data: &[u8]) -> Option<Rc<AotMethodTable>>;
}

#[cfg(test)]
mod tests;
