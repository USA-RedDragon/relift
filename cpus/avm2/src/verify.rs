use std::collections::{BTreeMap, BTreeSet, HashSet};

use swf::avm2::read::Reader;
use swf::avm2::types::{
    AbcFile, ConstantPool, Index, MethodBody, MethodFlags, Multiname, Namespace, Op,
};
use swf::error::AbcParseError;
use swf::extensions::ReadSwfExt;

use crate::effect::{ScopeEffect, can_throw, effect, is_terminator, multiname, runtime_parts};
use crate::error::{Pool, Refusal, VerifyError};
use crate::module::Module;

/// Offset used in [`Refusal`]s that concern an exception-table entry rather
/// than an instruction.
const TABLE: u32 = u32::MAX;

/// One reachable instruction with the heights it starts with.
#[derive(Clone, Debug, PartialEq)]
pub struct Instruction {
    /// Byte offset in the body's code.
    pub offset: u32,
    /// Encoded length in bytes.
    pub len: u32,
    /// The decoded instruction.
    pub op: Op,
    /// Operand-stack height before it runs.
    pub stack_in: u32,
    /// Local scope-stack height before it runs (entries above
    /// `init_scope_depth`).
    pub scope_in: u32,
    /// Index of the block holding it.
    pub block: usize,
}

/// How control reaches a successor block.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum EdgeKind {
    /// The next instruction in the code.
    Fallthrough,
    /// A taken conditional branch or a `jump`.
    Taken,
    /// The default of a `lookupswitch`.
    Default,
    /// Case `n` of a `lookupswitch`.
    Case(u32),
    /// An exception caught by the handler with this exception-table index.
    Exception(usize),
}

/// One control-flow edge.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub struct Edge {
    /// How control gets there.
    pub kind: EdgeKind,
    /// The successor block.
    pub block: usize,
}

/// A basic block: instructions `start..end`. Exception edges leave from the
/// throwing instruction inside the block, so they are listed on the block
/// that holds it.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Block {
    /// First instruction index.
    pub start: usize,
    /// One past the last instruction index.
    pub end: usize,
    /// Successors, normal edges first, then exception edges.
    pub successors: Vec<Edge>,
}

/// One exception-table entry.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Handler {
    /// Byte offset where the covered range starts.
    pub from: u32,
    /// Byte offset one past the covered range.
    pub to: u32,
    /// Byte offset of the handler code.
    pub target: u32,
    /// The handler's first instruction, when some instruction in the range
    /// can throw; `None` for an entry no instruction reaches.
    pub entry: Option<usize>,
}

/// A verified method body.
#[derive(Clone, Debug, PartialEq)]
pub struct Verified {
    /// Reachable instructions in offset order.
    pub instructions: Vec<Instruction>,
    /// Basic blocks in offset order; block 0 is the entry.
    pub blocks: Vec<Block>,
    /// The exception table, in table order.
    pub handlers: Vec<Handler>,
    /// The body's `max_stack`.
    pub max_stack: u32,
    /// The body's `num_locals`.
    pub num_locals: u32,
    /// The local scope-stack limit, `max_scope_depth - init_scope_depth`.
    pub scope_limit: u32,
}

impl Verified {
    /// The index of the instruction at a byte offset.
    pub fn index_of(&self, offset: u32) -> Option<usize> {
        self.instructions
            .binary_search_by_key(&offset, |i| i.offset)
            .ok()
    }

    /// The register-window slot of operand-stack depth `depth`.
    pub fn stack_slot(&self, depth: u32) -> u32 {
        self.num_locals + depth
    }
}

struct Decoded {
    len: u32,
    op: Op,
    targets: Vec<(EdgeKind, u32)>,
}

struct Ctx<'a> {
    abc: &'a AbcFile,
    body: &'a MethodBody,
    flags: MethodFlags,
}

/// Verifies method body `body` of `module`.
pub fn verify(module: &Module, body: usize) -> Result<Verified, VerifyError> {
    verify_body(module.abc(), body).map_err(|refusal| VerifyError { body, refusal })
}

fn verify_body(abc: &AbcFile, index: usize) -> Result<Verified, Refusal> {
    let body = abc.method_bodies.get(index).ok_or(Refusal::NoSuchBody)?;
    let method_index = body.method.as_u30();
    let method = abc
        .methods
        .get(method_index as usize)
        .ok_or(Refusal::NoSuchMethod {
            method: method_index,
        })?;
    let variadic = method
        .flags
        .intersects(MethodFlags::NEED_ARGUMENTS | MethodFlags::NEED_REST);
    let needed = 1 + method.params.len() as u64 + u64::from(variadic);
    if u64::from(body.num_locals) < needed {
        return Err(Refusal::TooFewLocals {
            num_locals: body.num_locals,
            needed,
        });
    }
    if body.code.is_empty() {
        return Err(Refusal::EmptyCode);
    }
    let scope_limit = body
        .max_scope_depth
        .checked_sub(body.init_scope_depth)
        .ok_or(Refusal::ScopeDepths {
            init: body.init_scope_depth,
            max: body.max_scope_depth,
        })?;
    let ctx = Ctx {
        abc,
        body,
        flags: method.flags,
    };
    for (i, e) in body.exceptions.iter().enumerate() {
        check_handler_names(&ctx, i, e.type_name.as_u30(), e.variable_name.as_u30())?;
    }
    let (code, used) = decode(&ctx)?;
    let handlers = check_handlers(&ctx, &code, &used)?;
    let mut instructions: Vec<Instruction> = Vec::with_capacity(code.len());
    let mut targets = Vec::with_capacity(code.len());
    for (&offset, d) in &code {
        instructions.push(Instruction {
            offset,
            len: d.len,
            op: d.op.clone(),
            stack_in: 0,
            scope_in: 0,
            block: 0,
        });
        targets.push(&d.targets);
    }
    let at = |offset: u32| {
        instructions
            .binary_search_by_key(&offset, |i| i.offset)
            .ok()
    };
    let handler_entry: Vec<Option<usize>> = handlers
        .iter()
        .map(|h| h.entry.and_then(|_| at(h.target)))
        .collect();
    heights(
        &ctx,
        &mut instructions,
        &targets,
        &handlers,
        &handler_entry,
        scope_limit,
    )?;
    let blocks = blocks(&mut instructions, &targets, &handlers, &handler_entry);
    let handlers = handlers
        .into_iter()
        .zip(&handler_entry)
        .map(|(h, e)| Handler { entry: *e, ..h })
        .collect();
    Ok(Verified {
        instructions,
        blocks,
        handlers,
        max_stack: body.max_stack,
        num_locals: body.num_locals,
        scope_limit,
    })
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Byte {
    Free,
    Start,
    Inside,
}

fn read_at(code: &[u8], pos: usize) -> Result<(Op, u32), Refusal> {
    let slice = &code[pos..];
    let mut reader = Reader::new(slice);
    let offset = pos as u32;
    match reader.read_op() {
        Ok(op) => Ok((op, reader.pos(slice) as u32)),
        Err(AbcParseError::IllegalOpcode { opcode }) => {
            Err(Refusal::IllegalOpcode { offset, opcode })
        }
        Err(_) => Err(Refusal::Truncated { offset }),
    }
}

fn decode(ctx: &Ctx<'_>) -> Result<(BTreeMap<u32, Decoded>, Vec<bool>), Refusal> {
    let code = &ctx.body.code;
    let len = code.len();
    let mut bytes = vec![Byte::Free; len];
    let mut out = BTreeMap::new();
    let mut used = vec![false; ctx.body.exceptions.len()];
    let mut seen: HashSet<i64> = HashSet::new();
    let mut worklist: Vec<u32> = vec![0];
    while let Some(start) = worklist.pop() {
        let mut pos = start as usize;
        loop {
            if pos >= len {
                return Err(Refusal::FlowPastEnd { offset: pos as u32 });
            }
            match bytes[pos] {
                Byte::Start => break,
                Byte::Inside => return Err(Refusal::Overlap { offset: pos as u32 }),
                Byte::Free => {}
            }
            let offset = pos as u32;
            let (op, op_len) = read_at(code, pos)?;
            let next = pos + op_len as usize;
            if can_throw(&op) {
                for (i, e) in ctx.body.exceptions.iter().enumerate() {
                    if e.from_offset <= offset && offset < e.to_offset {
                        if e.target_offset as usize >= len {
                            return Err(Refusal::BadHandler { handler: i });
                        }
                        if seen.insert(i64::from(e.target_offset)) {
                            worklist.push(e.target_offset);
                        }
                        used[i] = true;
                    }
                }
            }
            let mut targets = Vec::new();
            match &op {
                Op::IfEq { offset: rel }
                | Op::IfFalse { offset: rel }
                | Op::IfGe { offset: rel }
                | Op::IfGt { offset: rel }
                | Op::IfLe { offset: rel }
                | Op::IfLt { offset: rel }
                | Op::IfNe { offset: rel }
                | Op::IfNge { offset: rel }
                | Op::IfNgt { offset: rel }
                | Op::IfNle { offset: rel }
                | Op::IfNlt { offset: rel }
                | Op::IfStrictEq { offset: rel }
                | Op::IfStrictNe { offset: rel }
                | Op::IfTrue { offset: rel }
                | Op::Jump { offset: rel } => {
                    let t = check_target(code, &bytes, &seen, offset, next as i64, *rel)?;
                    targets.push((EdgeKind::Taken, t));
                    if seen.insert(i64::from(t)) {
                        worklist.push(t);
                    }
                }
                Op::LookupSwitch(switch) => {
                    let base = i64::from(offset);
                    let cases = std::iter::once((EdgeKind::Default, switch.default_offset)).chain(
                        switch
                            .case_offsets
                            .iter()
                            .enumerate()
                            .map(|(n, rel)| (EdgeKind::Case(n as u32), *rel)),
                    );
                    for (kind, rel) in cases {
                        let t = check_target(code, &bytes, &seen, offset, base, rel)?;
                        targets.push((kind, t));
                        if seen.insert(i64::from(t)) {
                            worklist.push(t);
                        }
                    }
                }
                _ => {}
            }
            check_op(ctx, offset, &op)?;
            for b in &mut bytes[pos + 1..next] {
                if *b != Byte::Free {
                    return Err(Refusal::Overlap { offset });
                }
                *b = Byte::Inside;
            }
            bytes[pos] = Byte::Start;
            let terminator = is_terminator(&op);
            out.insert(
                offset,
                Decoded {
                    len: op_len,
                    op,
                    targets,
                },
            );
            if terminator {
                break;
            }
            pos = next;
        }
    }
    for (&offset, d) in &out {
        for &(_, t) in &d.targets {
            if bytes[t as usize] != Byte::Start {
                return Err(Refusal::BranchIntoInstruction { offset, target: t });
            }
        }
    }
    Ok((out, used))
}

fn check_target(
    code: &[u8],
    bytes: &[Byte],
    seen: &HashSet<i64>,
    offset: u32,
    base: i64,
    rel: i32,
) -> Result<u32, Refusal> {
    let target = base + i64::from(rel);
    if target < 0 || target >= code.len() as i64 {
        return Err(Refusal::BranchOutOfRange { offset, target });
    }
    let t = target as u32;
    if bytes[t as usize] == Byte::Inside {
        return Err(Refusal::BranchIntoInstruction { offset, target: t });
    }
    if rel < 0 && !seen.contains(&target) {
        match read_at(code, t as usize) {
            Ok((Op::Label, _)) => {}
            _ => return Err(Refusal::BackwardBranchNotLabel { offset, target: t }),
        }
    }
    Ok(t)
}

fn bad(offset: u32, pool: Pool, index: u32) -> Refusal {
    Refusal::BadIndex {
        offset,
        pool,
        index,
    }
}

fn in_pool(offset: u32, pool: Pool, index: u32, len: usize, zero_ok: bool) -> Result<(), Refusal> {
    if (index == 0 && !zero_ok) || index as usize > len {
        return Err(bad(offset, pool, index));
    }
    Ok(())
}

fn namespace(cp: &ConstantPool, offset: u32, index: u32) -> Result<(), Refusal> {
    in_pool(offset, Pool::Namespace, index, cp.namespaces.len(), true)?;
    if index == 0 {
        return Ok(());
    }
    let name = match &cp.namespaces[index as usize - 1] {
        Namespace::Namespace(s)
        | Namespace::Package(s)
        | Namespace::PackageInternal(s)
        | Namespace::Protected(s)
        | Namespace::Explicit(s)
        | Namespace::StaticProtected(s)
        | Namespace::Private(s) => s.as_u30(),
    };
    in_pool(offset, Pool::String, name, cp.strings.len(), true)
}

fn namespace_set(cp: &ConstantPool, offset: u32, index: u32) -> Result<(), Refusal> {
    in_pool(
        offset,
        Pool::NamespaceSet,
        index,
        cp.namespace_sets.len(),
        false,
    )?;
    let set = &cp.namespace_sets[index as usize - 1];
    for ns in set {
        namespace(cp, offset, ns.as_u30())?;
    }
    if set.len() == 1 && set[0].as_u30() == 0 {
        return Err(bad(offset, Pool::NamespaceSet, index));
    }
    Ok(())
}

fn check_multiname(
    cp: &ConstantPool,
    offset: u32,
    index: Index<Multiname>,
    depth: u32,
) -> Result<&Multiname, Refusal> {
    let name = multiname(cp, index).map_err(|(p, i)| bad(offset, p, i))?;
    let string =
        |s: Index<String>| in_pool(offset, Pool::String, s.as_u30(), cp.strings.len(), true);
    match name {
        Multiname::QName {
            namespace: ns,
            name,
        }
        | Multiname::QNameA {
            namespace: ns,
            name,
        } => {
            namespace(cp, offset, ns.as_u30())?;
            string(*name)?;
        }
        Multiname::RTQName { name } | Multiname::RTQNameA { name } => string(*name)?,
        Multiname::RTQNameL | Multiname::RTQNameLA => {}
        Multiname::Multiname {
            namespace_set: set,
            name,
        }
        | Multiname::MultinameA {
            namespace_set: set,
            name,
        } => {
            namespace_set(cp, offset, set.as_u30())?;
            string(*name)?;
        }
        Multiname::MultinameL { namespace_set: set }
        | Multiname::MultinameLA { namespace_set: set } => {
            namespace_set(cp, offset, set.as_u30())?;
        }
        Multiname::TypeName {
            base_type,
            parameters,
        } => {
            let type_name = Refusal::BadTypeName {
                index: index.as_u30(),
            };
            if depth > 8 || parameters.len() != 1 {
                return Err(type_name);
            }
            if runtime_parts(check_multiname(cp, offset, *base_type, depth + 1)?) != 0 {
                return Err(type_name);
            }
            let param = parameters[0];
            if param.as_u30() != 0
                && runtime_parts(check_multiname(cp, offset, param, depth + 1)?) != 0
            {
                return Err(type_name);
            }
        }
    }
    Ok(name)
}

fn static_multiname(
    cp: &ConstantPool,
    offset: u32,
    index: Index<Multiname>,
) -> Result<(), Refusal> {
    if runtime_parts(check_multiname(cp, offset, index, 0)?) != 0 {
        return Err(Refusal::RuntimeName {
            offset,
            index: index.as_u30(),
        });
    }
    Ok(())
}

fn check_handler_names(
    ctx: &Ctx<'_>,
    handler: usize,
    type_name: u32,
    variable_name: u32,
) -> Result<(), Refusal> {
    let cp = &ctx.abc.constant_pool;
    if type_name != 0 {
        static_multiname(cp, TABLE, Index::new(type_name))?;
    }
    if variable_name != 0 {
        let name = check_multiname(cp, TABLE, Index::new(variable_name), 0)?;
        match name {
            Multiname::QName { .. } | Multiname::Multiname { .. } => {}
            _ => return Err(Refusal::BadHandler { handler }),
        }
    }
    Ok(())
}

fn check_op(ctx: &Ctx<'_>, offset: u32, op: &Op) -> Result<(), Refusal> {
    let cp = &ctx.abc.constant_pool;
    let num_locals = ctx.body.num_locals;
    let local = |index: u32| {
        if index >= num_locals {
            Err(Refusal::LocalOutOfRange {
                offset,
                index,
                num_locals,
            })
        } else {
            Ok(())
        }
    };
    let string =
        |s: &Index<String>| in_pool(offset, Pool::String, s.as_u30(), cp.strings.len(), false);
    match op {
        Op::GetLocal { index }
        | Op::SetLocal { index }
        | Op::Kill { index }
        | Op::DecLocal { index }
        | Op::DecLocalI { index }
        | Op::IncLocal { index }
        | Op::IncLocalI { index } => local(*index)?,
        Op::HasNext2 {
            object_register,
            index_register,
        } => {
            local(*object_register)?;
            local(*index_register)?;
            if object_register == index_register {
                return Err(Refusal::SameHasNextRegisters { offset });
            }
        }
        Op::CallMethod { .. } => return Err(Refusal::CallMethod { offset }),
        Op::FindDef { index }
        | Op::GetLex { index }
        | Op::Coerce { index }
        | Op::IsType { index }
        | Op::AsType { type_name: index } => static_multiname(cp, offset, *index)?,
        Op::CallProperty { index, .. }
        | Op::CallPropLex { index, .. }
        | Op::CallPropVoid { index, .. }
        | Op::CallSuper { index, .. }
        | Op::CallSuperVoid { index, .. }
        | Op::ConstructProp { index, .. }
        | Op::GetProperty { index }
        | Op::SetProperty { index }
        | Op::InitProperty { index }
        | Op::DeleteProperty { index }
        | Op::GetSuper { index }
        | Op::SetSuper { index }
        | Op::FindProperty { index }
        | Op::FindPropStrict { index }
        | Op::GetDescendants { index } => {
            check_multiname(cp, offset, *index, 0)?;
        }
        Op::GetSlot { index }
        | Op::SetSlot { index }
        | Op::GetGlobalSlot { index }
        | Op::SetGlobalSlot { index } => {
            if *index == 0 {
                return Err(Refusal::ZeroSlot { offset });
            }
        }
        Op::Dxns { index } => {
            if !ctx.flags.contains(MethodFlags::SET_DXNS) {
                return Err(Refusal::DxnsWithoutFlag { offset });
            }
            string(index)?;
        }
        Op::DxnsLate => {
            if !ctx.flags.contains(MethodFlags::SET_DXNS) {
                return Err(Refusal::DxnsWithoutFlag { offset });
            }
        }
        Op::NewActivation => {
            if !ctx.flags.contains(MethodFlags::NEED_ACTIVATION) {
                return Err(Refusal::ActivationWithoutFlag { offset });
            }
        }
        Op::PushInt { value } => in_pool(offset, Pool::Int, value.as_u30(), cp.ints.len(), false)?,
        Op::PushUint { value } => {
            in_pool(offset, Pool::Uint, value.as_u30(), cp.uints.len(), false)?
        }
        Op::PushDouble { value } => in_pool(
            offset,
            Pool::Double,
            value.as_u30(),
            cp.doubles.len(),
            false,
        )?,
        Op::PushString { value } => string(value)?,
        Op::PushNamespace { value } => namespace(cp, offset, value.as_u30())?,
        Op::Debug { register_name, .. } => string(register_name)?,
        Op::DebugFile { file_name } => string(file_name)?,
        Op::CallStatic { index, .. } | Op::NewFunction { index }
            if index.as_u30() as usize >= ctx.abc.methods.len() =>
        {
            return Err(bad(offset, Pool::Method, index.as_u30()));
        }
        Op::NewClass { index } if index.as_u30() as usize >= ctx.abc.classes.len() => {
            return Err(bad(offset, Pool::Class, index.as_u30()));
        }
        Op::NewCatch { index } if index.as_u30() as usize >= ctx.body.exceptions.len() => {
            return Err(bad(offset, Pool::Exception, index.as_u30()));
        }
        _ => {}
    }
    Ok(())
}

fn check_handlers(
    ctx: &Ctx<'_>,
    code: &BTreeMap<u32, Decoded>,
    used: &[bool],
) -> Result<Vec<Handler>, Refusal> {
    let len = ctx.body.code.len() as u64;
    let mut out = Vec::with_capacity(used.len());
    for (i, e) in ctx.body.exceptions.iter().enumerate() {
        if used[i] {
            let (from, to, target) = (e.from_offset, e.to_offset, e.target_offset);
            if from > to || u64::from(to) > len || target < to || !code.contains_key(&target) {
                return Err(Refusal::BadHandler { handler: i });
            }
        }
        out.push(Handler {
            from: e.from_offset,
            to: e.to_offset,
            target: e.target_offset,
            entry: used[i].then_some(0),
        });
    }
    Ok(out)
}

#[derive(Clone, PartialEq, Eq)]
struct State {
    stack: u32,
    scope: Vec<bool>,
}

fn arrive(
    states: &mut [Option<State>],
    worklist: &mut Vec<usize>,
    instructions: &[Instruction],
    target: usize,
    state: &State,
) -> Result<(), Refusal> {
    match &states[target] {
        None => {
            states[target] = Some(state.clone());
            worklist.push(target);
            Ok(())
        }
        Some(old) => {
            let offset = instructions[target].offset;
            if old.stack != state.stack {
                return Err(Refusal::StackMismatch {
                    offset,
                    expected: old.stack,
                    found: state.stack,
                });
            }
            if old.scope.len() != state.scope.len() {
                return Err(Refusal::ScopeMismatch {
                    offset,
                    expected: old.scope.len() as u32,
                    found: state.scope.len() as u32,
                });
            }
            if let Some(depth) = old.scope.iter().zip(&state.scope).position(|(a, b)| a != b) {
                return Err(Refusal::ScopeKindMismatch {
                    offset,
                    depth: depth as u32,
                });
            }
            Ok(())
        }
    }
}

fn heights(
    ctx: &Ctx<'_>,
    instructions: &mut [Instruction],
    targets: &[&Vec<(EdgeKind, u32)>],
    handlers: &[Handler],
    handler_entry: &[Option<usize>],
    scope_limit: u32,
) -> Result<(), Refusal> {
    let max_stack = ctx.body.max_stack;
    let cp = &ctx.abc.constant_pool;
    let mut states: Vec<Option<State>> = vec![None; instructions.len()];
    let mut worklist = vec![0];
    states[0] = Some(State {
        stack: 0,
        scope: Vec::new(),
    });
    let catch = State {
        stack: 1,
        scope: Vec::new(),
    };
    let index = |instructions: &[Instruction], offset: u32| {
        instructions
            .binary_search_by_key(&offset, |i| i.offset)
            .expect("decoded target")
    };
    while let Some(i) = worklist.pop() {
        let mut state = states[i].clone().expect("queued with a state");
        let offset = instructions[i].offset;
        let op = instructions[i].op.clone();
        if can_throw(&op) {
            for (h, handler) in handlers.iter().enumerate() {
                if let Some(entry) = handler_entry[h]
                    && handler.from <= offset
                    && offset < handler.to
                {
                    if max_stack < 1 {
                        return Err(Refusal::StackOverflow {
                            offset: handler.target,
                            height: 1,
                            max: max_stack,
                        });
                    }
                    arrive(&mut states, &mut worklist, instructions, entry, &catch)?;
                }
            }
        }
        let fx = effect(&op, cp).map_err(|(pool, index)| bad(offset, pool, index))?;
        let height = u64::from(state.stack);
        if height < fx.pops {
            return Err(Refusal::StackUnderflow {
                offset,
                height: state.stack,
                pops: fx.pops,
            });
        }
        let after = height - fx.pops + fx.pushes;
        if after > u64::from(max_stack) {
            return Err(Refusal::StackOverflow {
                offset,
                height: after,
                max: max_stack,
            });
        }
        match fx.scope {
            ScopeEffect::None => {}
            ScopeEffect::Push { with } => {
                if state.scope.len() as u64 >= u64::from(scope_limit) {
                    return Err(Refusal::ScopeOverflow {
                        offset,
                        max: scope_limit,
                    });
                }
                state.scope.push(with);
            }
            ScopeEffect::Pop => {
                if state.scope.pop().is_none() {
                    return Err(Refusal::ScopeUnderflow { offset });
                }
            }
            ScopeEffect::Read(index) => {
                if usize::from(index) >= state.scope.len() {
                    return Err(Refusal::ScopeIndex {
                        offset,
                        index,
                        height: state.scope.len() as u32,
                    });
                }
            }
        }
        state.stack = after as u32;
        if !is_terminator(&op) {
            arrive(&mut states, &mut worklist, instructions, i + 1, &state)?;
        }
        for &(_, t) in targets[i] {
            let t = index(instructions, t);
            arrive(&mut states, &mut worklist, instructions, t, &state)?;
        }
    }
    for (ins, state) in instructions.iter_mut().zip(states) {
        let state = state.expect("every decoded instruction is reached");
        ins.stack_in = state.stack;
        ins.scope_in = state.scope.len() as u32;
    }
    Ok(())
}

fn blocks(
    instructions: &mut [Instruction],
    targets: &[&Vec<(EdgeKind, u32)>],
    handlers: &[Handler],
    handler_entry: &[Option<usize>],
) -> Vec<Block> {
    let index = |instructions: &[Instruction], offset: u32| {
        instructions
            .binary_search_by_key(&offset, |i| i.offset)
            .expect("decoded target")
    };
    let n = instructions.len();
    let mut leaders = BTreeSet::from([0]);
    for i in 0..n {
        for &(_, t) in targets[i] {
            leaders.insert(index(instructions, t));
        }
        if (is_terminator(&instructions[i].op) || !targets[i].is_empty()) && i + 1 < n {
            leaders.insert(i + 1);
        }
        if i > 0 && instructions[i - 1].offset + instructions[i - 1].len != instructions[i].offset {
            leaders.insert(i);
        }
    }
    leaders.extend(handler_entry.iter().flatten().copied());
    let starts: Vec<usize> = leaders.into_iter().collect();
    let mut out: Vec<Block> = Vec::with_capacity(starts.len());
    for (b, &start) in starts.iter().enumerate() {
        let end = starts.get(b + 1).copied().unwrap_or(n);
        for ins in &mut instructions[start..end] {
            ins.block = b;
        }
        out.push(Block {
            start,
            end,
            successors: Vec::new(),
        });
    }
    for block in &mut out {
        let last = block.end - 1;
        let mut edges = Vec::new();
        if !is_terminator(&instructions[last].op) {
            edges.push(Edge {
                kind: EdgeKind::Fallthrough,
                block: instructions[last + 1].block,
            });
        }
        for &(kind, t) in targets[last] {
            edges.push(Edge {
                kind,
                block: instructions[index(instructions, t)].block,
            });
        }
        let mut caught = BTreeSet::new();
        for ins in &instructions[block.start..block.end] {
            if !can_throw(&ins.op) {
                continue;
            }
            for (h, handler) in handlers.iter().enumerate() {
                if let Some(entry) = handler_entry[h]
                    && handler.from <= ins.offset
                    && ins.offset < handler.to
                {
                    caught.insert(Edge {
                        kind: EdgeKind::Exception(h),
                        block: instructions[entry].block,
                    });
                }
            }
        }
        edges.extend(caught);
        block.successors = edges;
    }
    out
}
