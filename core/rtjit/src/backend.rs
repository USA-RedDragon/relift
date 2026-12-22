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
    /// The code uses an operation the compiled tier does not take.
    Unsupported(String),
}

impl std::fmt::Display for Error {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            Error::Host(m) => write!(f, "no code generator for this host: {m}"),
            Error::Compile(m) => write!(f, "code generation failed: {m}"),
            Error::Unsupported(m) => write!(f, "not compiled: {m}"),
        }
    }
}

impl std::error::Error for Error {}

/// Position-independent machine code and `(start, end, source location)` ranges.
pub type CodeWithLocations = (Vec<u8>, Vec<(u32, u32, u32)>);

/// A code generator for the host.
pub struct Backend {
    isa: OwnedTargetIsa,
}

impl Backend {
    /// The backend for the host this process runs on. Debug builds and unit
    /// tests always verify; release callers can ask for verification explicitly.
    ///
    /// # Errors
    ///
    /// Cranelift has no backend for the host.
    pub fn host() -> Result<Backend, Error> {
        Self::host_with(cfg!(any(test, debug_assertions)))
    }

    /// The host backend with an explicit Cranelift IR verifier policy.
    ///
    /// # Errors
    ///
    /// Cranelift has no backend for the host.
    pub fn host_with(verify: bool) -> Result<Backend, Error> {
        Self::configured(verify, "speed", false)
    }

    /// First-pass compiler for cold traces.
    ///
    /// # Errors
    /// The host backend or single-pass register allocator is unavailable.
    pub fn quick(verify: bool) -> Result<Backend, Error> {
        Self::configured(verify, "none", true)
    }

    /// Builds a comparison backend without optimization, retaining the verifier policy.
    ///
    /// # Errors
    /// The host backend is unavailable.
    pub fn unoptimized(&self) -> Result<Backend, Error> {
        Self::configured(self.verifies(), "none", false)
    }

    fn configured(verify: bool, opt: &str, quick: bool) -> Result<Backend, Error> {
        let mut flags = settings::builder();
        if quick {
            flags
                .set("regalloc_algorithm", "single_pass")
                .map_err(|e| Error::Host(e.to_string()))?;
            flags
                .set("unwind_info", "false")
                .map_err(|e| Error::Host(e.to_string()))?;
        }
        flags
            .set("enable_verifier", if verify { "true" } else { "false" })
            .map_err(|e| Error::Host(e.to_string()))?;
        flags
            .set("opt_level", opt)
            .map_err(|e| Error::Host(e.to_string()))?;
        flags
            .set("is_pic", "true")
            .map_err(|e| Error::Host(e.to_string()))?;
        let mut isa = cranelift_codegen::isa::lookup(target_lexicon::Triple::host())
            .map_err(|e| Error::Host(e.to_string()))?;
        // Every x86-64 host relift runs on has CMPXCHG16B (a guest's
        // 16-byte compare and swap needs it).
        if cfg!(target_arch = "x86_64") {
            isa.enable("has_cmpxchg16b")
                .map_err(|e| Error::Host(e.to_string()))?;
        }
        let isa = isa
            .finish(settings::Flags::new(flags))
            .map_err(|e| Error::Host(e.to_string()))?;
        Ok(Backend { isa })
    }

    /// Whether Cranelift's IR verifier is enabled.
    pub fn verifies(&self) -> bool {
        self.isa.flags().enable_verifier()
    }

    /// The host's calling convention for generated functions.
    pub fn call_conv(&self) -> CallConv {
        self.isa.default_call_conv()
    }

    /// The frontend configuration of the host, for `FunctionBuilder::finalize`.
    pub fn frontend_config(&self) -> cranelift_codegen::isa::TargetFrontendConfig {
        self.isa.frontend_config()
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

    /// Compiles `func` and gives, besides the code, each range of code with
    /// the source location its instructions carry: `(start, end, location)`.
    ///
    /// # Errors
    ///
    /// The function does not verify or does not compile, or the code needs
    /// relocations (generated code must be position independent and call
    /// only through pointers it is given).
    pub fn compile_with_locs(&self, func: Function) -> Result<CodeWithLocations, Error> {
        self.compile_in(&mut Context::for_function(func))
    }

    pub(crate) fn compile_in(&self, ctx: &mut Context) -> Result<CodeWithLocations, Error> {
        let base = ctx.func.params.base_srcloc();
        let code = ctx
            .compile(&*self.isa, &mut ControlPlane::default())
            .map_err(|e| Error::Compile(format!("{:?}", e.inner)))?;
        if !code.buffer.relocs().is_empty() {
            return Err(Error::Compile(format!(
                "{} relocations in generated code",
                code.buffer.relocs().len()
            )));
        }
        let locs = code
            .buffer
            .get_srclocs_sorted()
            .iter()
            .map(|m| {
                let at = if m.loc.is_abs() {
                    m.loc.as_abs()
                } else {
                    m.loc.relocate(base)
                };
                (m.start, m.end, if at.is_default() { 0 } else { at.bits() })
            })
            .collect();
        Ok((code.code_buffer().to_vec(), locs))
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
    fn verification_is_on_in_tests_and_optional_for_timed_code() {
        let checked = Backend::host().expect("host backend");
        assert!(checked.verifies());
        let mut invalid = checked.constant(1);
        invalid.signature.returns.clear();
        assert!(matches!(checked.compile(invalid), Err(Error::Compile(_))));

        let timed = Backend::host_with(false).expect("host backend");
        assert!(!timed.verifies());
        assert_eq!(
            timed.compile(timed.constant(42)).unwrap(),
            checked.compile(checked.constant(42)).unwrap()
        );
    }

    #[test]
    fn quick_uses_single_pass_without_disabling_verification() {
        let quick = Backend::quick(true).unwrap();
        assert!(quick.verifies());
        assert_eq!(
            quick.isa.flags().regalloc_algorithm().to_string(),
            "single_pass"
        );
        assert_eq!(quick.isa.flags().opt_level().to_string(), "none");
    }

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
