"""lldb script: for the BSD system calls hello makes that the macOS layer does
not answer yet, print each call's arguments (and path strings) at its
`mov x16, #N` in libsystem_kernel, then after the `svc #0x80` the result,
the carry flag (set: x0 is an errno) and the bytes the kernel wrote back.

    lldb -b -o 'command script import sccap.py' -o sccap_arm -o 'process launch -- a b' ./hello
"""

import lldb

SITES = {
    "getattrlist": 220,
    "__csrctl": 483,
    "__proc_info": 336,
    "__shm_open": 266,
    "socket": 97,
    "__crossarch_trap": 38,
    "__map_with_linking_np": 550,
    "getfsstat64": 347,
    "getfsstat": 347,
}
NR_AT = {}
DYLD_SITES = {0x2E88: 220, 0x4E00: 483, 0x5EF0: 550, 0x6004: 336, 0x66E4: 347, 0x69A4: 97, 0x8129C: 38}
BY_BARE = {k.lstrip("_"): v for k, v in SITES.items()}
PENDING = {}


def cstr(proc, addr):
    err = lldb.SBError()
    s = proc.ReadCStringFromMemory(addr, 1024, err)
    return s if err.Success() else "?"


def mem(proc, addr, n):
    if not addr or n <= 0:
        return ""
    err = lldb.SBError()
    b = proc.ReadMemory(addr, min(n, 0x400), err)
    return b.hex() if err.Success() else "?"


def before(frame, loc, extra):
    regs = [frame.FindRegister("x%d" % i).GetValueAsUnsigned() for i in range(6)]
    target = frame.GetThread().GetProcess().GetTarget()
    sym = frame.GetSymbol().GetName() or ""
    nr = NR_AT.get(frame.GetPC()) or BY_BARE.get(sym.lstrip("_"))
    if nr is None:
        print("unmapped %s" % sym)
        return False
    pc = frame.GetPC()
    if sym.lstrip("_") not in BY_BARE and pc not in NR_AT:
        return False
    if pc not in NR_AT:
        NR_AT[pc] = nr
        a = target.BreakpointCreateByAddress(pc + 8)
        a.SetScriptCallbackFunction("sccap.after")
        a.SetAutoContinue(True)
    proc = frame.GetThread().GetProcess()
    PENDING[frame.GetThread().GetThreadID()] = (nr, regs)
    note = ""
    if nr == 220 or nr == 266:
        note = " path %r" % cstr(proc, regs[0])
    if nr == 220:
        note += " attrlist %s" % mem(proc, regs[1], 24)
    if nr == 550:
        note += " regions %s link %s" % (mem(proc, regs[0], 40 * regs[1]), mem(proc, regs[2], regs[3]))
    mod = frame.GetModule().GetFileSpec().GetFilename()
    print("call %d %s args %s%s" % (nr, mod, " ".join(hex(r) for r in regs), note))
    return False


def after(frame, loc, extra):
    tid = frame.GetThread().GetThreadID()
    nr, a = PENDING.pop(tid, (None, None))
    if nr is None:
        return False
    proc = frame.GetThread().GetProcess()
    x0 = frame.FindRegister("x0").GetValueAsUnsigned()
    x1 = frame.FindRegister("x1").GetValueAsUnsigned()
    c = (frame.FindRegister("cpsr").GetValueAsUnsigned() >> 29) & 1
    out = ""
    if not c:
        if nr == 220:
            out = mem(proc, a[2], min(a[3], 0x400))
        elif nr == 483:
            out = mem(proc, a[1], a[2])
        elif nr == 336:
            out = mem(proc, a[4], a[5])
        elif nr == 347 and a[0]:
            out = mem(proc, a[0], a[1])
    print("ret  %d x0 %#x x1 %#x carry %d out %s" % (nr, x0, x1, c, out))
    return False


def arm(debugger, command, result, internal_dict):
    """Name breakpoints on each stub (resolved when libsystem_kernel loads); the one after its svc is made on first hit."""
    target = debugger.GetSelectedTarget()
    for name in SITES:
        b = target.BreakpointCreateByRegex("^_*%s$" % name.lstrip("_"))
        b.SetScriptCallbackFunction("sccap.before")
        b.SetAutoContinue(True)
    for m in target.module_iter():
        if m.GetFileSpec().GetFilename() != "dyld":
            continue
        base = m.GetObjectFileHeaderAddress().GetLoadAddress(target)
        for off, nr in DYLD_SITES.items():
            NR_AT[base + off] = nr
            b = target.BreakpointCreateByAddress(base + off)
            b.SetScriptCallbackFunction("sccap.before")
            b.SetAutoContinue(True)
            a = target.BreakpointCreateByAddress(base + off + 8)
            a.SetScriptCallbackFunction("sccap.after")
            a.SetAutoContinue(True)
    print("armed %d, dyld %d" % (len(SITES), len(NR_AT)))


def __lldb_init_module(debugger, internal_dict):
    debugger.HandleCommand("command script add -f sccap.arm sccap_arm")
