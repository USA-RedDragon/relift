use swf::avm2::types::{ConstantPool, Index, Multiname, Op};

use crate::error::Pool;

/// What one instruction does to the operand stack and the scope stack.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Effect {
    /// Operand-stack entries the instruction consumes, runtime multiname
    /// parts included.
    pub pops: u64,
    /// Operand-stack entries it produces.
    pub pushes: u64,
    /// What it does to the scope stack.
    pub scope: ScopeEffect,
}

/// The scope-stack part of an [`Effect`].
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ScopeEffect {
    /// Leaves the scope stack alone.
    None,
    /// `pushscope` (`with: false`) or `pushwith` (`with: true`).
    Push {
        /// Whether the new entry is a `with` scope.
        with: bool,
    },
    /// `popscope`.
    Pop,
    /// `getscopeobject`: reads the entry at this index of the local scope
    /// stack.
    Read(u8),
}

/// Whether control never falls through to the next instruction.
pub fn is_terminator(op: &Op) -> bool {
    matches!(
        op,
        Op::Jump { .. } | Op::LookupSwitch(_) | Op::Throw | Op::ReturnValue | Op::ReturnVoid
    )
}

/// Whether the instruction can throw, so an exception handler covering it is
/// reachable from it (avmplus `opcodes.tbl`, as Ruffle's verifier uses it).
pub fn can_throw(op: &Op) -> bool {
    !matches!(
        op,
        Op::Bkpt
            | Op::BkptLine { .. }
            | Op::Timestamp
            | Op::PushByte { .. }
            | Op::PushDouble { .. }
            | Op::PushFalse
            | Op::PushInt { .. }
            | Op::PushNamespace { .. }
            | Op::PushNaN
            | Op::PushNull
            | Op::PushShort { .. }
            | Op::PushString { .. }
            | Op::PushTrue
            | Op::PushUint { .. }
            | Op::PushUndefined
            | Op::Dup
            | Op::Swap
            | Op::Pop
            | Op::TypeOf
            | Op::GetGlobalScope
            | Op::GetScopeObject { .. }
            | Op::GetOuterScope { .. }
            | Op::GetGlobalSlot { .. }
            | Op::GetLocal { .. }
            | Op::SetLocal { .. }
            | Op::Kill { .. }
            | Op::Label
            | Op::Jump { .. }
            | Op::IfTrue { .. }
            | Op::IfFalse { .. }
            | Op::IfStrictEq { .. }
            | Op::IfStrictNe { .. }
            | Op::LookupSwitch { .. }
            | Op::Nop
            | Op::Not
            | Op::PopScope
            | Op::ReturnVoid
    )
}

/// The multiname at `index` of the pool; index 0 and indices past the end
/// are refused, as Ruffle refuses them for every instruction operand.
pub(crate) fn multiname(
    pool: &ConstantPool,
    index: Index<Multiname>,
) -> Result<&Multiname, (Pool, u32)> {
    let i = index.as_u30();
    i.checked_sub(1)
        .and_then(|i| pool.multinames.get(i as usize))
        .ok_or((Pool::Multiname, i))
}

/// Operand-stack entries a multiname takes at run time: the namespace of an
/// `RTQName`, the name of a `MultinameL`, both for an `RTQNameL`.
pub(crate) fn runtime_parts(name: &Multiname) -> u64 {
    match name {
        Multiname::RTQName { .. } | Multiname::RTQNameA { .. } => 1,
        Multiname::MultinameL { .. } | Multiname::MultinameLA { .. } => 1,
        Multiname::RTQNameL | Multiname::RTQNameLA => 2,
        Multiname::QName { .. }
        | Multiname::QNameA { .. }
        | Multiname::Multiname { .. }
        | Multiname::MultinameA { .. }
        | Multiname::TypeName { .. } => 0,
    }
}

fn rt(pool: &ConstantPool, index: Index<Multiname>) -> Result<u64, (Pool, u32)> {
    multiname(pool, index).map(runtime_parts)
}

/// The stack and scope effect of `op`, reading the multiname kinds it names
/// from `pool`; a multiname index the pool doesn't hold is refused with the
/// pool and the index.
pub fn effect(op: &Op, pool: &ConstantPool) -> Result<Effect, (Pool, u32)> {
    let s = |pops: u64, pushes: u64| Effect {
        pops,
        pushes,
        scope: ScopeEffect::None,
    };
    Ok(match op {
        Op::Add
        | Op::AddI
        | Op::BitAnd
        | Op::BitOr
        | Op::BitXor
        | Op::Divide
        | Op::Equals
        | Op::GreaterEquals
        | Op::GreaterThan
        | Op::In
        | Op::InstanceOf
        | Op::IsTypeLate
        | Op::AsTypeLate
        | Op::LessEquals
        | Op::LessThan
        | Op::LShift
        | Op::Modulo
        | Op::Multiply
        | Op::MultiplyI
        | Op::RShift
        | Op::StrictEquals
        | Op::Subtract
        | Op::SubtractI
        | Op::URShift
        | Op::HasNext
        | Op::NextName
        | Op::NextValue => s(2, 1),
        Op::ApplyType { num_types } => s(u64::from(*num_types) + 1, 1),
        Op::AsType { .. }
        | Op::BitNot
        | Op::Coerce { .. }
        | Op::CoerceA
        | Op::CoerceB
        | Op::CoerceD
        | Op::CoerceI
        | Op::CoerceO
        | Op::CoerceS
        | Op::CoerceU
        | Op::ConvertB
        | Op::ConvertD
        | Op::ConvertI
        | Op::ConvertO
        | Op::ConvertS
        | Op::ConvertU
        | Op::Decrement
        | Op::DecrementI
        | Op::Increment
        | Op::IncrementI
        | Op::Negate
        | Op::NegateI
        | Op::Not
        | Op::TypeOf
        | Op::IsType { .. }
        | Op::EscXAttr
        | Op::EscXElem
        | Op::CheckFilter
        | Op::Sxi1
        | Op::Sxi8
        | Op::Sxi16
        | Op::Li8
        | Op::Li16
        | Op::Li32
        | Op::Lf32
        | Op::Lf64
        | Op::GetSlot { .. }
        | Op::NewClass { .. } => s(1, 1),
        Op::Bkpt
        | Op::BkptLine { .. }
        | Op::Debug { .. }
        | Op::DebugFile { .. }
        | Op::DebugLine { .. }
        | Op::Nop
        | Op::Label
        | Op::Timestamp
        | Op::Dxns { .. }
        | Op::Kill { .. }
        | Op::IncLocal { .. }
        | Op::IncLocalI { .. }
        | Op::DecLocal { .. }
        | Op::DecLocalI { .. }
        | Op::Jump { .. }
        | Op::ReturnVoid => s(0, 0),
        Op::Call { num_args } => s(u64::from(*num_args) + 2, 1),
        Op::CallMethod { num_args, .. }
        | Op::CallStatic { num_args, .. }
        | Op::Construct { num_args } => s(u64::from(*num_args) + 1, 1),
        Op::ConstructSuper { num_args } => s(u64::from(*num_args) + 1, 0),
        Op::CallProperty { index, num_args }
        | Op::CallPropLex { index, num_args }
        | Op::CallSuper { index, num_args }
        | Op::ConstructProp { index, num_args } => {
            s(u64::from(*num_args) + 1 + rt(pool, *index)?, 1)
        }
        Op::CallPropVoid { index, num_args } | Op::CallSuperVoid { index, num_args } => {
            s(u64::from(*num_args) + 1 + rt(pool, *index)?, 0)
        }
        Op::DeleteProperty { index }
        | Op::GetProperty { index }
        | Op::GetSuper { index }
        | Op::GetDescendants { index } => s(1 + rt(pool, *index)?, 1),
        Op::SetProperty { index } | Op::InitProperty { index } | Op::SetSuper { index } => {
            s(2 + rt(pool, *index)?, 0)
        }
        Op::FindProperty { index } | Op::FindPropStrict { index } => s(rt(pool, *index)?, 1),
        Op::FindDef { index } | Op::GetLex { index } => {
            multiname(pool, *index)?;
            s(0, 1)
        }
        Op::Dup => s(1, 2),
        Op::Swap => s(2, 2),
        Op::Pop
        | Op::DxnsLate
        | Op::SetLocal { .. }
        | Op::SetGlobalSlot { .. }
        | Op::IfTrue { .. }
        | Op::IfFalse { .. }
        | Op::LookupSwitch(_)
        | Op::ReturnValue
        | Op::Throw => s(1, 0),
        Op::IfEq { .. }
        | Op::IfNe { .. }
        | Op::IfGe { .. }
        | Op::IfGt { .. }
        | Op::IfLe { .. }
        | Op::IfLt { .. }
        | Op::IfNge { .. }
        | Op::IfNgt { .. }
        | Op::IfNle { .. }
        | Op::IfNlt { .. }
        | Op::IfStrictEq { .. }
        | Op::IfStrictNe { .. }
        | Op::SetSlot { .. }
        | Op::Si8
        | Op::Si16
        | Op::Si32
        | Op::Sf32
        | Op::Sf64 => s(2, 0),
        Op::GetGlobalScope
        | Op::GetGlobalSlot { .. }
        | Op::GetLocal { .. }
        | Op::GetOuterScope { .. }
        | Op::HasNext2 { .. }
        | Op::NewActivation
        | Op::NewCatch { .. }
        | Op::NewFunction { .. }
        | Op::PushByte { .. }
        | Op::PushDouble { .. }
        | Op::PushFalse
        | Op::PushInt { .. }
        | Op::PushNamespace { .. }
        | Op::PushNaN
        | Op::PushNull
        | Op::PushShort { .. }
        | Op::PushString { .. }
        | Op::PushTrue
        | Op::PushUint { .. }
        | Op::PushUndefined => s(0, 1),
        Op::NewArray { num_args } => s(u64::from(*num_args), 1),
        Op::NewObject { num_args } => s(2 * u64::from(*num_args), 1),
        Op::GetScopeObject { index } => Effect {
            pops: 0,
            pushes: 1,
            scope: ScopeEffect::Read(*index),
        },
        Op::PushScope => Effect {
            pops: 1,
            pushes: 0,
            scope: ScopeEffect::Push { with: false },
        },
        Op::PushWith => Effect {
            pops: 1,
            pushes: 0,
            scope: ScopeEffect::Push { with: true },
        },
        Op::PopScope => Effect {
            pops: 0,
            pushes: 0,
            scope: ScopeEffect::Pop,
        },
    })
}
