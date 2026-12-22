/**
 * FreeBSD's prebuilt Rust alloc retains landing pads even with panic=abort.
 * OpenOrbis libunwind supplies _Unwind_Resume. Rust panics abort directly;
 * if a foreign exception reaches a Rust frame, stop at the Itanium ABI
 * personality callback rather than unwind through the non-unwinding C ABI.
 */
#include "core.h"
#include <stdlib.h>
#include <unwind.h>

_Unwind_Reason_Code rust_eh_personality(int version, _Unwind_Action actions,
                                        _Unwind_Exception_Class exception_class,
                                        struct _Unwind_Exception *exception,
                                        struct _Unwind_Context *context)
{
    (void)version;
    (void)actions;
    (void)exception_class;
    (void)exception;
    (void)context;
    rl_emergency_report("foreign exception reached a non-unwinding Rust frame");
    abort();
}
