"""lldb script: a backtrace at dyld's getattrlist and getfsstat stubs and at
libsystem_kernel's getattrlist, to see who asks and why.

    lldb -b -o 'command script import bt.py' -o 'process launch -s -- a b' -o bt_arm -o continue ./hello
"""

import lldb

DYLD = {0x2E88: "getattrlist", 0x66E4: "getfsstat64"}


def hit(frame, loc, extra):
    t = frame.GetThread()
    print("== %s" % (frame.GetSymbol().GetName() or hex(frame.GetPC())))
    for i, f in enumerate(t.frames):
        if i > 8:
            break
        print("   #%d %s %s+%#x" % (i, f.GetModule().GetFileSpec().GetFilename(), f.GetSymbol().GetName(),
                                   f.GetPC() - f.GetSymbol().GetStartAddress().GetLoadAddress(t.GetProcess().GetTarget())))
    return False


def arm(debugger, command, result, internal_dict):
    target = debugger.GetSelectedTarget()
    for m in target.module_iter():
        if m.GetFileSpec().GetFilename() == "dyld":
            base = m.GetObjectFileHeaderAddress().GetLoadAddress(target)
            for off in DYLD:
                b = target.BreakpointCreateByAddress(base + off)
                b.SetScriptCallbackFunction("bt.hit")
                b.SetAutoContinue(True)
    b = target.BreakpointCreateByName("getattrlist", "libsystem_kernel.dylib")
    b.SetScriptCallbackFunction("bt.hit")
    b.SetAutoContinue(True)


def __lldb_init_module(debugger, internal_dict):
    debugger.HandleCommand("command script add -f bt.arm bt_arm")
