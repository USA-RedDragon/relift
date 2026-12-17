"""Loop versioning over relift's lifted C (measurement tool, x64-tso lane).

Finds the call-free loops of every lifted function: strongly connected sets
of blocks (`L_<pc>: { ... }`) with one entry block, no guest call, system
call, trap or indirect jump inside (the loop may still leave through one).
Loops nest: a loop with a call inside is opened at its entry and searched
again for inner call-free loops.

    loopver.py stats FILE...        counts, one line per file and a total
    loopver.py version IN OUT       IN with every call-free loop versioned:
                                    a plain copy entered when rl_guest_mt
                                    is 0, the ordered original otherwise

Ordered accesses are rl_ldar/rl_stlr (x86 built with RELIFT_X86_TSO_POC=1,
where stack accesses are already plain). For arm64-guest C, which has no
ordered accesses, --arm64 counts rl_ldN/rl_stN whose address is not SP or
FP (r31, r29) plus constants as the ones an x86 build would order.
"""

import re
import sys

LABEL = re.compile(r"^L_([0-9a-f]+): \{$")
GOTO = re.compile(r"goto L_([0-9a-f]+);")
CALLS = re.compile(
    r"\b(linux_[0-9a-f]+\(|RL_CALL\(|RL_JUMP\(|rl_svc|rl_brk\(|rl_undefined\(|rl_align_fault\("
    r"|rl_x86_trap\(|rl_x86_guard_trap\(|rl_dispatch|rl_call_guest\(|rl_fp_raise\()"
)
ORDERED = re.compile(r"\brl_(ldar|stlr)\(")
PLAIN_ACC = re.compile(r"\brl_(ld|st)(8|16|32|64|128)\(mem, ([A-Za-z0-9_]+)")


def functions(lines):
    """Yields (start, end) line ranges of lifted function bodies."""
    i, n = 0, len(lines)
    while i < n:
        if lines[i].startswith("RL_TEXT RL_LIFTED("):
            j = i + 1
            while j < n and lines[j] != "}":
                if LABEL.match(lines[j]):
                    k = j + 1
                    while k < n and lines[k] != "}":
                        k += 1
                    j = k + 1
                    continue
                j += 1
            yield i, j
            i = j + 1
        else:
            i += 1


class Block:
    def __init__(self, pc, start, end, lines):
        self.pc = pc
        self.start, self.end = start, end
        body = lines[start + 1 : end]
        self.body = body
        self.gotos = set(GOTO.findall("\n".join(body)))
        self.call = any(CALLS.search(l) for l in body)
        self.falls = True
        for l in body:
            s = l.strip()
            top = l.startswith("    ") and not l.startswith("     ")
            if top and (s.startswith("goto L_") or s.startswith("RL_JUMP(") or s.startswith("RL_CALL(")
                        or (" return " in " " + s and not s.startswith("if"))):
                self.falls = False
        self.size = len(body)


def parse(lines, a, b):
    """Blocks of the function at lines [a, b), the switch entry targets, the first block."""
    blocks, order, entries = {}, [], set()
    in_switch = False
    i = a
    while i < b:
        l = lines[i]
        if l.startswith("    switch (c->pc)"):
            in_switch = True
        elif in_switch and l == "    }":
            in_switch = False
        elif in_switch:
            entries.update(GOTO.findall(l))
        m = LABEL.match(l)
        if m:
            j = i + 1
            while lines[j] != "}":
                j += 1
            blk = Block(m.group(1), i, j, lines)
            blocks[blk.pc] = blk
            order.append(blk.pc)
            i = j
        i += 1
    succ = {}
    for k, pc in enumerate(order):
        s = set(g for g in blocks[pc].gotos if g in blocks)
        if blocks[pc].falls and k + 1 < len(order):
            s.add(order[k + 1])
        succ[pc] = s
    return blocks, order, succ, entries


def sccs(nodes, succ):
    """Tarjan over `nodes` (a set), edges restricted to it."""
    index, low, stack, on, out = {}, {}, [], set(), []
    counter = [0]
    for root in nodes:
        if root in index:
            continue
        work = [(root, iter(sorted(succ[root] & nodes)))]
        index[root] = low[root] = counter[0]
        counter[0] += 1
        stack.append(root)
        on.add(root)
        while work:
            v, it = work[-1]
            nxt = next(it, None)
            if nxt is not None:
                if nxt not in index:
                    index[nxt] = low[nxt] = counter[0]
                    counter[0] += 1
                    stack.append(nxt)
                    on.add(nxt)
                    work.append((nxt, iter(sorted(succ[nxt] & nodes))))
                elif nxt in on:
                    low[v] = min(low[v], index[nxt])
            else:
                work.pop()
                if work:
                    low[work[-1][0]] = min(low[work[-1][0]], low[v])
                if low[v] == index[v]:
                    comp = set()
                    while True:
                        w = stack.pop()
                        on.discard(w)
                        comp.add(w)
                        if w == v:
                            break
                    out.append(comp)
    return out


def loops(blocks, order, succ, entries):
    """The versionable loops: (header, set of blocks)."""
    pred = {pc: set() for pc in order}
    for pc, s in succ.items():
        for t in s:
            pred[t].add(pc)
    ext = {order[0]}
    found = []

    def search(nodes):
        for comp in sccs(nodes, succ):
            if len(comp) == 1:
                (v,) = comp
                if v not in succ[v]:
                    continue
            heads = {v for v in comp if (pred[v] - comp) or v in ext}
            if len(heads) == 1 and not any(blocks[v].call for v in comp):
                found.append((heads.pop(), comp, comp & set(entries)))
            elif heads:
                search(comp - heads)

    search(set(order))
    return found


def stack_vars(body):
    """Block-local values that hold SP or FP plus constants (arm64 C)."""
    st = set()
    for l in body:
        m = re.match(r"\s+uint64_t (v\d+) = (r31|r29);", l)
        if m:
            st.add(m.group(1))
            continue
        m = re.match(r"\s+uint64_t (v\d+) = (v\d+) [+-] UINT64_C\(0x[0-9a-f]+\);", l)
        if m and m.group(2) in st:
            st.add(m.group(1))
    return st


def count_ordered(body, arm64):
    if not arm64:
        return sum(len(ORDERED.findall(l)) for l in body)
    st = stack_vars(body)
    n = 0
    for l in body:
        for m in PLAIN_ACC.finditer(l):
            if m.group(3) not in st and m.group(3) not in ("r31", "r29"):
                n += 1
    return n


def stats(paths, arm64):
    tot = [0, 0, 0, 0, 0, 0, 0]
    for p in paths:
        lines = open(p, encoding="utf-8", errors="replace").read().split("\n")
        c = [0, 0, 0, 0, 0, 0, 0]
        for a, b in functions(lines):
            blocks, order, succ, entries = parse(lines, a, b)
            if not order:
                continue
            c[0] += sum(count_ordered(blocks[pc].body, arm64) for pc in order)
            c[2] += sum(blocks[pc].size for pc in order)
            for _, comp, _ in loops(blocks, order, succ, entries):
                c[1] += sum(count_ordered(blocks[pc].body, arm64) for pc in comp)
                c[3] += sum(blocks[pc].size for pc in comp)
                c[4] += 1
            c[5] += 1
            for comp in sccs(set(order), succ):
                if len(comp) > 1 or any(v in succ[v] for v in comp):
                    c[6] += sum(count_ordered(blocks[pc].body, arm64) for pc in comp)
        for k in range(7):
            tot[k] += c[k]
        if len(paths) < 50:
            print(f"{p}: ordered {c[0]} in-loops {c[1]} lines {c[2]} loop-lines {c[3]} loops {c[4]} fns {c[5]}")
    o, ol, ln, ll, nl, nf, oa = tot
    print(f"TOTAL ordered {o} in-any-loop {oa} ({100.0 * oa / max(o, 1):.1f}%) "
          f"in-call-free-loops {ol} ({100.0 * ol / max(o, 1):.1f}%) "
          f"lines {ln} duplicated {ll} (+{100.0 * ll / max(ln, 1):.1f}%) loops {nl} functions {nf}")


def plain(line):
    line = re.sub(r"\brl_ldar\(mem, ([^,]+), (\d+)\)", lambda m: f"rl_ld{8 * int(m.group(2))}(mem, {m.group(1)})", line)
    return re.sub(
        r"\brl_stlr\(mem, ([^,]+), (\d+), \(uint64_t\)\((.*)\)\);",
        lambda m: f"rl_st{8 * int(m.group(2))}(mem, {m.group(1)}, (uint{8 * int(m.group(2))}_t)({m.group(3)}));",
        line,
    )


def version(src, dst):
    lines = open(src, encoding="utf-8").read().split("\n")
    edits = []
    selectors = {}
    for a, b in functions(lines):
        blocks, order, succ, entries = parse(lines, a, b)
        if not order:
            continue
        selectors[a] = set()
        for h, comp, re_entries in loops(blocks, order, succ, entries):
            ents = {h} | re_entries
            selectors[a].update(ents)
            edits.append((a, b, blocks, order, comp, ents))
    out = list(lines)
    inserts = {}
    for a, b, blocks, order, comp, ents in edits:
        # Keep back edges in this copy; an exit into another versioned loop
        # must go through its selector, just like an exit from the ordered body.
        def copy_target(pc):
            suffix = "_p" if pc in comp else "_v" if pc in selectors[a] else ""
            return f"L_{pc}{suffix}"

        inside = set()
        for pc in comp:
            inside.update(range(blocks[pc].start, blocks[pc].end))
        for i in range(a, b):
            if i not in inside:
                for e in ents:
                    out[i] = out[i].replace(f"goto L_{e};", f"goto L_{e}_v;")
        copy = []
        for k, pc in enumerate(order):
            if pc not in comp:
                continue
            blk = blocks[pc]
            copy.append(f"L_{pc}_p: {{")
            for l in blk.body:
                l = GOTO.sub(lambda m: f"goto {copy_target(m.group(1))};", l)
                copy.append(plain(l))
            if blk.falls and k + 1 < len(order):
                copy.append(f"    goto {copy_target(order[k + 1])};")
            copy.append("}")
        for e in sorted(ents):
            k = order.index(e)
            if k > 0 and order[k - 1] not in comp and blocks[order[k - 1]].falls:
                inserts.setdefault(blocks[e].start, []).append([f"    goto L_{e}_v;"])
            copy += [f"L_{e}_v: {{",
                     f"    if (!__atomic_load_n(&rl_guest_mt, __ATOMIC_RELAXED)) goto L_{e}_p;",
                     f"    goto L_{e};", "}"]
        inserts.setdefault(b, []).append(copy)
    final = []
    for i, l in enumerate(out):
        for chunk in inserts.get(i, []):
            final.extend(chunk)
        final.append(l)
    text = "\n".join(final)
    text = text.replace('#include "relift_prelude.h"', '#include "relift_prelude.h"\nextern int rl_guest_mt;', 1)
    open(dst, "w", encoding="utf-8").write(text)
    print(f"versioned {len(edits)} loops")


if __name__ == "__main__":
    args = sys.argv[1:]
    arm64 = "--arm64" in args
    args = [x for x in args if x != "--arm64"]
    if args and args[0] == "stats":
        stats(args[1:], arm64)
    elif len(args) == 3 and args[0] == "version":
        version(args[1], args[2])
    else:
        sys.exit(__doc__)
