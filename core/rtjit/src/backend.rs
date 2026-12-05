//! The Cranelift backend for the host the program runs on.

use cranelift_codegen::ir::{AbiParam, Function, InstBuilder, Signature, UserFuncName, types};
use cranelift_codegen::isa::{CallConv, OwnedTargetIsa};
use cranelift_codegen::settings::{self, Configurable};
use cranelift_codegen::{Context, control::ControlPlane};
use cranelift_frontend::{FunctionBuilder, FunctionBuilderContext};

/// Why code could not be made.
#[derive(Debug)]
pub enum Error {
    /// Cranelift has no backend for this host.
    Host(String),
    /// The function did not compile.
    Compile(String),
}

impl std::fmt::Display for Error {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            Error::Host(m) => write!(f, "no code generator for this host: {m}"),
            Error::Compile(m) => write!(f, "code generation failed: {m}"),
        }
    }
}

impl std::error::Error for Error {}

/// A code generator for the host.
pub struct Backend {
    isa: OwnedTargetIsa,
}

impl Backend {
    /// The backend for the host this process runs on.
    ///
    /// # Errors
    ///
    /// Cranelift has no backend for the host.
    pub fn host() -> Result<Backend, Error> {
        let mut flags = settings::builder();
        flags
            .set("opt_level", "speed")
            .map_err(|e| Error::Host(e.to_string()))?;
        flags
            .set("is_pic", "true")
            .map_err(|e| Error::Host(e.to_string()))?;
        let isa = cranelift_codegen::isa::lookup(target_lexicon::Triple::host())
            .map_err(|e| Error::Host(e.to_string()))?
            .finish(settings::Flags::new(flags))
            .map_err(|e| Error::Host(e.to_string()))?;
        Ok(Backend { isa })
    }

    /// The host's calling convention for generated functions.
    pub fn call_conv(&self) -> CallConv {
        self.isa.default_call_conv()
    }

    /// The pointer type of the host.
    pub fn pointer(&self) -> types::Type {
        self.isa.pointer_type()
    }

    /// Compiles `func` to position-independent machine code.
    ///
    /// # Errors
    ///
    /// The function does not verify or does not compile.
    pub fn compile(&self, func: Function) -> Result<Vec<u8>, Error> {
        let mut ctx = Context::for_function(func);
        let code = ctx
            .compile(&*self.isa, &mut ControlPlane::default())
            .map_err(|e| Error::Compile(format!("{:?}", e.inner)))?;
        Ok(code.code_buffer().to_vec())
    }

    /// The lifted-code signature `uint64_t f(rl_ctx *c, uint8_t *mem)`: the
    /// one every lifted and generated function shares.
    pub fn lifted_signature(&self) -> Signature {
        let mut sig = Signature::new(self.call_conv());
        sig.params.push(AbiParam::new(self.pointer()));
        sig.params.push(AbiParam::new(self.pointer()));
        sig.returns.push(AbiParam::new(types::I64));
        sig
    }

    /// A function with the lifted signature that returns the constant
    /// `value`: the smallest generated function, for tests of the code path.
    pub fn constant(&self, value: u64) -> Function {
        let mut func =
            Function::with_name_signature(UserFuncName::user(0, 0), self.lifted_signature());
        let mut fctx = FunctionBuilderContext::new();
        let mut b = FunctionBuilder::new(&mut func, &mut fctx);
        let entry = b.create_block();
        b.append_block_params_for_function_params(entry);
        b.switch_to_block(entry);
        b.seal_block(entry);
        let v = b.ins().iconst(types::I64, value as i64);
        b.ins().return_(&[v]);
        b.finalize(self.isa.frontend_config());
        func
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_host_backend_compiles_a_function_of_the_lifted_signature() {
        let be = Backend::host().expect("a backend for the test host");
        let code = be.compile(be.constant(0x1234_5678_9abc)).expect("compiles");
        assert!(!code.is_empty());
        #[cfg(target_arch = "x86_64")]
        assert_eq!(
            code.last(),
            Some(&0xc3),
            "an x86-64 function ends in ret: {code:02x?}"
        );
    }
}
