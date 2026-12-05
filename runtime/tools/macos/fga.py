"""lldb script: fgetattrlist's attrlist, size and options at entry, and the
reply bytes, return and carry after the svc.

    lldb -b -o 'command script import fga.py' -o 'process launch -s -- a b' -o fga_arm -o continue ./hello
"""

import lldb

P = {}


def rd(proc, a, n):
    e = lldb.SBError()
    b = proc.ReadMemory(a, n, e)
    return b.hex() if e.Success() else "?"


def before(frame, loc, extra):
    r = [frame.FindRegister("x%d" % i).GetValueAsUnsigned() for i in range(5)]
    proc = frame.GetThread().GetProcess()
    P[frame.GetThread().GetThreadID()] = r
    print("call fd %d attrlist %s size %#x opts %#x" % (r[0], rd(proc, r[1], 24), r[3], r[4]))
    t = frame.GetThread().GetProcess().GetTarget()
    if not getattr(before, "armed", False):
        before.armed = True
        a = t.BreakpointCreateByAddress(frame.GetPC() + 8)
        a.SetScriptCallbackFunction("fga.after")
        a.SetAutoContinue(True)
    return False


def after(frame, loc, extra):
    r = P.pop(frame.GetThread().GetThreadID(), None)
    if not r:
        return False
    proc = frame.GetThread().GetProcess()
    x0 = frame.FindRegister("x0").GetValueAsUnsigned()
    c = (frame.FindRegister("cpsr").GetValueAsUnsigned() >> 29) & 1
    print("ret x0 %#x carry %d out %s" % (x0, c, rd(proc, r[2], min(r[3], 256)) if not c else ""))
    return False


def arm(debugger, command, result, internal_dict):
    b = debugger.GetSelectedTarget().BreakpointCreateByName("fgetattrlist", "libsystem_kernel.dylib")
    b.SetScriptCallbackFunction("fga.before")
    b.SetAutoContinue(True)


def __lldb_init_module(debugger, internal_dict):
    debugger.HandleCommand("command script add -f fga.arm fga_arm")
