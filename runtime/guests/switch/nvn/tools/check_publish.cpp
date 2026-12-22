// Read actual LLVM operands: symbol-looking text in asm, attributes or metadata
// is never a callee. The audit runs on unoptimized IR with stack slots promoted.
#include "llvm/IR/CFG.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/Module.h"
#include "llvm/IRReader/IRReader.h"
#include "llvm/Support/SourceMgr.h"
#include <map>
#include <set>
#include <vector>

using namespace llvm;

static bool branch(const Instruction *i)
{
#if LLVM_VERSION_MAJOR >= 23
    return isa<UncondBrInst, CondBrInst>(i);
#else
    return isa<BranchInst>(i);
#endif
}

[[noreturn]] static void reject(const Function &f, const Twine &reason)
{
    errs() << f.getName() << ": " << reason << '\n';
    exit(1);
}

// Require a single exit and a single direct publication. Reject exceptional
// exits and any region with no path to the exit (not a loop termination proof).
static CallInst *terminal(Function &f, StringRef target, bool accepted)
{
    ReturnInst *ret = nullptr;
    CallInst *publish = nullptr;
    for (auto &bb : f) {
        if (auto *r = dyn_cast<ReturnInst>(bb.getTerminator())) {
            if (ret)
                reject(f, "multiple exits around publication");
            ret = r;
        } else if (!branch(bb.getTerminator()) && !isa<SwitchInst>(bb.getTerminator())) {
            reject(f, "unexpected exit around publication");
        }
        for (auto &i : bb) {
            auto *call = dyn_cast<CallInst>(&i);
            if (call && call->getCalledFunction() && call->getCalledFunction()->getName() == target) {
                if (publish)
                    reject(f, "duplicate publication");
                publish = call;
            }
        }
    }
    if (!ret || !publish)
        reject(f, "missing publication or return");
    std::set<BasicBlock *> reaches;
    std::vector<BasicBlock *> work{ret->getParent()};
    while (!work.empty()) {
        auto *b = work.back();
        work.pop_back();
        if (reaches.insert(b).second)
            for (auto *pred : predecessors(b))
                work.push_back(pred);
    }
    if (reaches.size() != f.size())
        reject(f, "block cannot reach publication exit");
    if (!accepted) {
        // No branch (including an early return to a shared epilogue) can skip
        // the segment handoff: it immediately precedes the only return.
        if (publish->getNextNode() != ret)
            reject(f, "path bypasses terminal segment publication");
        return publish;
    }
    // Only the unconditional edge immediately following par_publish may
    // supply PAR_ACCEPTED (1). All other edges must supply PAR_REFUSED (0).
    auto *br = publish->getNextNode();
    auto *phi = dyn_cast_or_null<PHINode>(ret->getReturnValue());
    if (!branch(br) || br->getNumSuccessors() != 1 || br->getSuccessor(0) != ret->getParent() || !phi ||
        phi != &ret->getParent()->front() || phi->getNextNode() != ret)
        reject(f, "unexpected control flow after publication");
    for (unsigned i = 0; i < phi->getNumIncomingValues(); ++i) {
        auto *v = dyn_cast<ConstantInt>(phi->getIncomingValue(i));
        bool published = phi->getIncomingBlock(i) == publish->getParent();
        if (!v || !(published ? v->isOne() : v->isZero()))
            reject(f, "acceptance does not match publication");
    }
    return publish;
}

// The null result is the acceptance decision, not the later return of 1.
// Require an empty corridor: even a store or a helper returning normally on
// one path could otherwise commit a join before an unexamined refusal edge.
static void acceptance(Function &attempt, CallInst *publish)
{
    CallInst *prepare = nullptr;
    for (auto &i : instructions(attempt)) {
        auto *call = dyn_cast<CallInst>(&i);
        if (call && call->getCalledFunction() && call->getCalledFunction()->getName() == "par_prepare") {
            if (prepare)
                reject(attempt, "duplicate preparation");
            prepare = call;
        }
    }
    auto *cmp = prepare ? dyn_cast<ICmpInst>(prepare->getNextNode()) : nullptr;
    auto *br = cmp ? cmp->getNextNode() : nullptr;
    if (!cmp || cmp->getPredicate() != ICmpInst::ICMP_NE || cmp->getOperand(0) != prepare ||
        !isa<ConstantPointerNull>(cmp->getOperand(1)) || !branch(br) || br->getNumSuccessors() != 2 ||
        br->getOperand(0) != cmp || br->getSuccessor(1) != publish->getParent() ||
        publish->getParent()->getSinglePredecessor() != prepare->getParent() ||
        &publish->getParent()->front() != publish)
        reject(attempt, "successful preparation must enter publication immediately");
    if (!publish->doesNotThrow() || publish->hasFnAttr(Attribute::ReturnsTwice))
        reject(attempt, "unsafe publication call");
}

int main(int argc, char **argv)
{
    LLVMContext context;
    std::vector<std::unique_ptr<Module>> modules;
    std::map<StringRef, Function *> external;
    for (int i = 1; i < argc; ++i) {
        SMDiagnostic diagnostic;
        auto module = parseIRFile(argv[i], diagnostic, context);
        if (!module) {
            diagnostic.print(argv[0], errs());
            return 2;
        }
        for (auto &f : *module)
            if (!f.isDeclaration() && !f.hasLocalLinkage() && !external.emplace(f.getName(), &f).second)
                return 2;
        modules.push_back(std::move(module));
    }
    auto *attempt = modules.at(0)->getFunction("par_try");
    auto *publish = modules.at(0)->getFunction("par_publish");
    if (!attempt || !publish || attempt->isDeclaration() || publish->isDeclaration())
        return 2;
    acceptance(*attempt, terminal(*attempt, "par_publish", true));
    terminal(*publish, "nvn_rec_seg_publish", false);
    const std::set<StringRef> jumps{"setjmp", "_setjmp", "sigsetjmp", "__sigsetjmp", "longjmp",
                                    "_longjmp", "siglongjmp", "__longjmp_chk"};
    const std::set<StringRef> pure{"arena_mask",         "strlen",          "strncmp", "rl_frame_count",
                                   "nvn_vk_flush_epoch", "nvn_vk_submitted", "now_ns", "clock_gettime"};
    const std::set<StringRef> reviewed{"arena_publish",
                                       "draw_history_join",
                                       "gfx_publish",
                                       "marks_publish",
                                       "nvn_arena_mark",
                                       "nvn_arena_zero",
                                       "nvn_counters_publish_draws",
                                       "nvn_rec_seg_publish",
                                       "nvn_texset_log_publish",
                                       "nvn_texset_publish_uses",
                                       "nvn_vk_publish_idle_image",
                                       "publish_resident_write",
                                       "rctx_publish_state",
                                       "rl_frame_program_ran",
                                       "slot_busy_owner"};
    std::set<Function *> seen;
    std::vector<Function *> work{publish};
    while (!work.empty()) {
        auto *f = work.back();
        work.pop_back();
        if (!seen.insert(f).second)
            continue;
        for (auto &i : instructions(f)) {
            auto *call = dyn_cast<CallBase>(&i);
            if (!call)
                continue;
            if (call->isInlineAsm())
                reject(*f, "inline asm");
            auto *callee = call->getCalledFunction();
            if (!isa<CallInst>(i) || !callee)
                reject(*f, "indirect or unknown call");
            StringRef name = callee->getName();
            outs() << f->getName() << " -> " << name << '\n';
            if (jumps.count(name) || call->hasFnAttr(Attribute::ReturnsTwice))
                reject(*f, "nonlocal jump " + name);
            // Cross-unit C declarations often omit nounwind. Require it on
            // the actual definition in that case, never assume it by name.
            if (callee->isDeclaration() && external.count(name))
                callee = external.at(name);
            if (!call->doesNotThrow() && !callee->doesNotThrow())
                reject(*f, "may unwind " + name);
            switch (callee->getIntrinsicID()) {
            case Intrinsic::cttz:
            case Intrinsic::memcpy:
            case Intrinsic::memmove:
            case Intrinsic::memset:
            case Intrinsic::threadlocal_address:
                continue;
            default:
                break;
            }
            if (!pure.count(name) && !reviewed.count(name))
                reject(*f, "unreviewed call " + name);
            if (!pure.count(name) && !call->getType()->isVoidTy())
                reject(*f, "potentially fallible " + name);
            if (!callee->isDeclaration())
                work.push_back(callee);
            else if (name != "strlen" && name != "strncmp" && name != "clock_gettime")
                reject(*f, "unreviewed external " + name);
        }
    }
    outs() << "publication closure: " << seen.size() << " functions\n";
}